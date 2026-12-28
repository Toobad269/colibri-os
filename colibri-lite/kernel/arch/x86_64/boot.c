/* Colibri Lite -- booting.
   The firmware calls efi_main. Here we only collect what is needed
   later (screen, memory map). Then the firmware says goodbye, and from
   kernel_main on the PC belongs to Colibri alone. */
#include "efi.h"
#include "kernel.h"

static BootInfo boot_info;
static u8 kernel_stack[64 * 1024] __attribute__((aligned(16)));

void switch_stack(void (*f)(BootInfo *), void *stack_top, BootInfo *arg);
__asm__(
    ".globl switch_stack\n"
    "switch_stack:\n"
    "    mov %rcx, %rax\n"
    "    mov %rdx, %rsp\n"
    "    xor %ebp, %ebp\n"
    "    sub $32, %rsp\n"            /* shadow space required by the calling convention */
    "    mov %r8, %rcx\n"
    "    call *%rax\n"
    "1:  cli\n"
    "    hlt\n"
    "    jmp 1b\n");

static void efi_say(EFI_SYSTEM_TABLE *st, const char *s) {
    CHAR16 buf[128];
    int i = 0;
    while (*s && i < 126) {
        if (*s == '\n') buf[i++] = '\r';
        buf[i++] = (u8)*s++;
    }
    buf[i] = 0;
    st->ConOut->OutputString(st->ConOut, buf);
}

/* --- Load everything from \COLIBRI on the stick into memory ------------ */
#define MAX_STICK_FILES 2048
static StickFile *stick_files;
static int stick_count;
static u64 stick_bytes;

static void stick_read_dir(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *dir, const char *path, int depth) {
    static u8 entry_buf[1024];
    u8 *e = entry_buf;
    for (;;) {
        UINTN sz = sizeof(entry_buf);
        u16 *name;
        char child[160];
        int n = 0, i, lower;
        u64 attr, fsize;
        if (EFI_ERROR(dir->Read(dir, &sz, e)) || sz == 0) break;
        fsize = *(u64 *)(e + 8);
        attr = *(u64 *)(e + 72);
        name = (u16 *)(e + 80);
        if (name[0] == '.' && (!name[1] || name[1] == '.' || name[1] == '_' ||
                               (name[1] == 'D' && name[2] == 'S' && name[3] == '_') ||
                               (name[1] == 'T' && name[2] == 'r' && name[3] == 'a') ||
                               (name[1] == 'S' && name[2] == 'p' && name[3] == 'o') ||
                               (name[1] == 'f' && name[2] == 's' && name[3] == 'e')))
            continue;                                   /* ., .., the Mac's ._*, .DS_Store, .Trashes, .Spotlight, .fseventsd
                                                           -- but .ssh and other dot names of ours load */
        while (path[n]) { child[n] = path[n]; n++; }
        child[n++] = '/';
        {   /* A name all in capitals (an old 8.3 name like "APPS") becomes lower case, so programs
               need not guess paths; "Brief.txt" keeps its own spelling. Finding a file ignores case anyway. */
            int upper_only = 1;
            for (i = 0; name[i]; i++) if (name[i] >= 'a' && name[i] <= 'z') upper_only = 0;
            lower = upper_only;
        }
        for (i = 0; name[i] && n < 158; i++) {
            u16 c = name[i];
            if (lower && c >= 'A' && c <= 'Z') c += 32;
            if (c < 0x80) child[n++] = c;
            else if (c < 0x800 && n < 157) { child[n++] = 0xC0 | (c >> 6); child[n++] = 0x80 | (c & 63); }
            else child[n++] = '_';
        }
        child[n] = 0;
        if (stick_count >= MAX_STICK_FILES) return;
        if (attr & EFI_FILE_DIRECTORY) {
            EFI_FILE_PROTOCOL *sub;
            if (depth > 8) continue;
            memcpy(stick_files[stick_count].path, child, n + 1);
            stick_files[stick_count++].is_dir = 1;
            if (!EFI_ERROR(dir->Open(dir, &sub, name, 1, 0))) {
                stick_read_dir(bs, sub, child, depth + 1);
                sub->Close(sub);
            }
        } else {
            EFI_FILE_PROTOCOL *f;
            void *buf = 0;
            UINTN got = fsize;
            if (stick_bytes + fsize > 512ull * 1024 * 1024) continue;   /* at most 512 MB */
            if (EFI_ERROR(dir->Open(dir, &f, name, 1, 0))) continue;
            if (fsize && EFI_ERROR(bs->AllocatePool(EfiLoaderData, fsize, &buf))) { f->Close(f); continue; }
            if (fsize && EFI_ERROR(f->Read(f, &got, buf))) got = 0;
            f->Close(f);
            memcpy(stick_files[stick_count].path, child, n + 1);
            stick_files[stick_count].data = buf;
            stick_files[stick_count].size = got;
            stick_files[stick_count++].is_dir = 0;
            stick_bytes += got;
        }
    }
}

static void stick_read(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    EFI_GUID image_id = {0x5B1B31A1, 0x9562, 0x11d2, {0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
    EFI_GUID fs_id = {0x964E5B22, 0x6459, 0x11d2, {0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
    EFI_LOADED_IMAGE_PROTOCOL *li;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs;
    EFI_FILE_PROTOCOL *root, *colibri;
    CHAR16 name[] = {'C', 'O', 'L', 'I', 'B', 'R', 'I', 0};
    if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, sizeof(StickFile) * MAX_STICK_FILES, (void **)&stick_files))) return;
    memset(stick_files, 0, sizeof(StickFile) * MAX_STICK_FILES);
    if (EFI_ERROR(((EFI_STATUS (EFIAPI *)(EFI_HANDLE, EFI_GUID *, void **))bs->HandleProtocol)(image, &image_id, (void **)&li))) return;
    if (EFI_ERROR(((EFI_STATUS (EFIAPI *)(EFI_HANDLE, EFI_GUID *, void **))bs->HandleProtocol)(li->DeviceHandle, &fs_id, (void **)&fs))) return;
    if (EFI_ERROR(fs->OpenVolume(fs, &root))) return;
    if (EFI_ERROR(root->Open(root, &colibri, name, 1, 0))) { efi_say(st, "Folder \\COLIBRI is missing on the stick.\n"); return; }
    stick_read_dir(bs, colibri, "", 0);
    colibri->Close(colibri);
    {                                                   /* the rescue copy (outside \COLIBRI) */
        CHAR16 rp[] = {'E','F','I','\\','B','O','O','T','\\','R','E','S','C','U','E','.','P','A','K',0};
        EFI_FILE_PROTOCOL *f;
        static u8 info[512];
        EFI_GUID info_id = {0x09576E92, 0x6D3F, 0x11D2, {0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
        if (!EFI_ERROR(root->Open(root, &f, rp, 1, 0))) {
            UINTN isz = sizeof(info);
            if (!EFI_ERROR(f->GetInfo(f, &info_id, &isz, info))) {
                UINTN size = *(u64 *)(info + 8);
                void *buf = 0;
                if (size && size < 64ull * 1024 * 1024 && !EFI_ERROR(bs->AllocatePool(EfiLoaderData, size, &buf)) &&
                    !EFI_ERROR(f->Read(f, &size, buf))) {
                    boot_info.rescue = buf;
                    boot_info.rescue_size = size;
                }
            }
            f->Close(f);
        }
    }
    root->Close(root);
    boot_info.files = stick_files;
    boot_info.file_count = stick_count;
}

static int guid_equal(EFI_GUID *a, EFI_GUID *b) { return memcmp(a, b, sizeof(EFI_GUID)) == 0; }

/* Screen mode. Sharp only at the monitor's own ("native") resolution: the
   firmware often leaves a smaller one (e.g. 1920 x 1080 on a 2560 x 1440
   screen) and the monitor stretches it -- slightly blurry. The monitor
   tells its native size in its EDID; take exactly that mode. Without EDID:
   keep the firmware's mode if it is big enough, else the biggest up to 1920 x 1200. */
typedef struct { u32 size; u8 *edid; } EFI_EDID;
static void gop_choose_mode(EFI_BOOT_SERVICES *bs, EFI_GRAPHICS_OUTPUT_PROTOCOL *gop) {
    EFI_GUID active_id = {0xbd8c1056, 0x9f36, 0x44ec, {0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86}};
    EFI_GUID found_id = {0x1c0c34f6, 0xd380, 0x41fa, {0xa0, 0x49, 0x8a, 0xd0, 0x6c, 0x1a, 0x66, 0xaa}};
    EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *i;
    EFI_EDID *e = 0;
    UINTN sz;
    u32 m, best = gop->Mode->Mode, nw = 0, nh = 0;
    u64 best_area = 0;
    if ((!EFI_ERROR(bs->LocateProtocol(&active_id, 0, (void **)&e)) && e && e->size >= 128 && e->edid) ||
        (!EFI_ERROR(bs->LocateProtocol(&found_id, 0, (void **)&e)) && e && e->size >= 128 && e->edid)) {
        u8 *d = e->edid + 54;                              /* first detailed timing = native */
        if (d[0] | d[1]) {
            nw = d[2] | (u32)(d[4] & 0xF0) << 4;
            nh = d[5] | (u32)(d[7] & 0xF0) << 4;
        }
    }
    if (nw && nh) {
        for (m = 0; m < gop->Mode->MaxMode; m++) {
            if (EFI_ERROR(gop->QueryMode(gop, m, &sz, &i))) continue;
            if (i->PixelFormat <= 1 && i->HorizontalResolution == nw && i->VerticalResolution == nh) {
                boot_info.native = 1;
                if (m != gop->Mode->Mode) gop->SetMode(gop, m);
                return;
            }
        }
    }
    boot_info.edid_w = nw;
    boot_info.edid_h = nh;
    if (gop->Mode->Info->HorizontalResolution >= 1280) return;   /* no better idea: keep what the firmware chose */
    for (m = 0; m < gop->Mode->MaxMode; m++) {
        if (EFI_ERROR(gop->QueryMode(gop, m, &sz, &i))) continue;
        if (i->PixelFormat > 1 || i->HorizontalResolution > 1920 || i->VerticalResolution > 1200) continue;
        if ((u64)i->HorizontalResolution * i->VerticalResolution > best_area) {
            best_area = (u64)i->HorizontalResolution * i->VerticalResolution;
            best = m;
        }
    }
    if (best != gop->Mode->Mode) gop->SetMode(gop, best);
}

EFI_STATUS efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    EFI_GUID gop_id = {0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};
    EFI_GUID acpi_id = {0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = 0;
    UINTN sz = 0, map_key = 0, desc_size = 0, k;
    u32 version = 0;
    int attempt;

    bs->SetWatchdogTimer(0, 0, 0, 0);
    efi_say(st, "Colibri Lite " VERSION " is starting ...\n");

    if (EFI_ERROR(bs->LocateProtocol(&gop_id, 0, (void **)&gop)) || !gop) {
        efi_say(st, "No graphics output found. Colibri needs a UEFI display.\n");
        for (;;) bs->Stall(1000000);
    }
    gop_choose_mode(bs, gop);
    boot_info.fb_addr = gop->Mode->FrameBufferBase;
    boot_info.fb_size = gop->Mode->FrameBufferSize;
    boot_info.width = gop->Mode->Info->HorizontalResolution;
    boot_info.height = gop->Mode->Info->VerticalResolution;
    boot_info.pitch = gop->Mode->Info->PixelsPerScanLine;
    boot_info.bgr = gop->Mode->Info->PixelFormat == 1;

    for (k = 0; k < st->NumberOfTableEntries; k++)
        if (guid_equal(&st->ConfigurationTable[k].VendorGuid, &acpi_id))
            boot_info.rsdp = (u64)st->ConfigurationTable[k].VendorTable;

    efi_say(st, "Loading files from the stick ...\n");
    stick_read(image, st);

    /* Get the memory map and say goodbye to the firmware. This can fail
       the first time if the map has changed in the meantime --
       then simply get it again. */
    bs->GetMemoryMap(&sz, 0, &map_key, &desc_size, &version);
    sz += 16 * desc_size + 8192;
    if (EFI_ERROR(bs->AllocatePool(EfiLoaderData, sz, (void **)&boot_info.mmap))) {
        efi_say(st, "No memory for the memory map.\n");
        for (;;) bs->Stall(1000000);
    }
    for (attempt = 0; attempt < 8; attempt++) {
        UINTN s = sz;
        if (EFI_ERROR(bs->GetMemoryMap(&s, (EFI_MEMORY_DESCRIPTOR *)boot_info.mmap, &map_key, &desc_size, &version)))
            continue;
        boot_info.mmap_size = s;
        boot_info.desc_size = desc_size;
        if (!EFI_ERROR(bs->ExitBootServices(image, map_key))) break;
    }
    if (attempt == 8) {
        efi_say(st, "The firmware does not let Colibri take over.\n");
        for (;;) bs->Stall(1000000);
    }

    /* From here on there is no firmware any more. */
    cli();
    switch_stack(kernel_main, kernel_stack + sizeof(kernel_stack), &boot_info);
    return 0;
}
