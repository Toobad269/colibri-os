/* Colibri Lite -- the settings store.

   Every setting of the system and of every program lives here, as a typed
   entry ("system.setup_done" = a number, "netd.last_ip" = text ...). On the stick it is kept as a
   binary file, like the Windows registry or a macOS .plist:

     /system/settings.db    the settings
     /system/settings.bak   the same once more (a safety copy)

   Both carry a checksum and a counter. When loading, the newest copy whose
   checksum is right wins -- so a stick pulled out while saving, or a broken
   file, never loses everything.

   Programs reach it with c_pref_* (SDK). A key without a dot belongs to the
   program itself: "font_size" in the text editor means "texteditor.font_size".
   Changing another program's (or the system's) keys needs sudo. */
#include "kernel.h"

#define PREFS_FILE "/system/settings.db"
#define PREFS_BACKUP "/system/settings.bak"
#define PREFS_MAX 256
#define PREF_VALUE_MAX 200

typedef struct {
    char key[48];
    u8 type;                           /* C_PREF_* */
    u16 len;
    u8 value[PREF_VALUE_MAX];          /* numbers: 8 bytes, little end first */
} Pref;

static Pref prefs[PREFS_MAX];
static int pref_count;
static u32 pref_generation;

static u32 crc32(const u8 *p, u64 n) {
    u32 c = 0xFFFFFFFF;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & -(c & 1));
    }
    return ~c;
}

static Pref *pref_find(const char *key) {
    for (int i = 0; i < pref_count; i++) if (!strcmp(prefs[i].key, key)) return &prefs[i];
    return 0;
}

/* --- File format -------------------------------------------------------------
   header (24 bytes): "CLBPREFS", u32 version 1, u32 counter, u32 entry bytes, u32 crc32
   then per entry: u8 key length, key, u8 type, u16 value length, value */
#define HEADER 24

static int parse(const u8 *d, u64 size, Pref *out, int *count, u32 *gen) {
    u32 bytes, n = 0;
    u64 i = HEADER;
    if (size < HEADER || memcmp(d, "CLBPREFS", 8) || *(u32 *)(d + 8) != 1) return 0;
    bytes = *(u32 *)(d + 16);
    if (HEADER + (u64)bytes > size || crc32(d + HEADER, bytes) != *(u32 *)(d + 20)) return 0;
    while (i < HEADER + (u64)bytes && n < PREFS_MAX) {
        int kl = d[i], vl;
        if (kl == 0 || kl > 47 || i + 1 + kl + 3 > HEADER + (u64)bytes) return 0;
        memset(&out[n], 0, sizeof(Pref));
        memcpy(out[n].key, d + i + 1, kl);
        i += 1 + kl;
        out[n].type = d[i];
        vl = d[i + 1] | d[i + 2] << 8;
        i += 3;
        if (vl > PREF_VALUE_MAX || i + vl > HEADER + (u64)bytes) return 0;
        memcpy(out[n].value, d + i, vl);
        out[n].len = (u16)vl;
        i += vl;
        n++;
    }
    *count = (int)n;
    *gen = *(u32 *)(d + 12);
    return 1;
}

static void save(void) {
    static u8 buf[HEADER + PREFS_MAX * (1 + 48 + 3 + PREF_VALUE_MAX)];
    u64 i = HEADER;
    const char *files[2] = {PREFS_BACKUP, PREFS_FILE};
    for (int k = 0; k < pref_count; k++) {
        int kl = (int)strlen(prefs[k].key);
        buf[i] = (u8)kl;
        memcpy(buf + i + 1, prefs[k].key, kl);
        i += 1 + kl;
        buf[i] = prefs[k].type;
        buf[i + 1] = (u8)prefs[k].len;
        buf[i + 2] = (u8)(prefs[k].len >> 8);
        i += 3;
        memcpy(buf + i, prefs[k].value, prefs[k].len);
        i += prefs[k].len;
    }
    memcpy(buf, "CLBPREFS", 8);
    *(u32 *)(buf + 8) = 1;
    *(u32 *)(buf + 12) = ++pref_generation;
    *(u32 *)(buf + 16) = (u32)(i - HEADER);
    *(u32 *)(buf + 20) = crc32(buf + HEADER, i - HEADER);
    /* the backup first: it is saved to the stick before the main file
       (folders are saved in name order), so one of the two is always whole */
    for (int f = 0; f < 2; f++) {
        Node *n = node_find(files[f]);
        if (!n) n = node_create(files[f], 0);
        if (!n) continue;
        node_truncate(n, 0);
        node_write(n, 0, buf, i);
    }
    vault_require(PREFS_FILE);                  /* from now on it must be there (vault.c) */
}

/* --- For the kernel ------------------------------------------------------------- */
int prefs_get(const char *key, int *type, void *out, int max) {
    Pref *p = pref_find(key);
    int n;
    if (!p) return -C_ENOENT;
    n = p->len < max ? p->len : max;
    memcpy(out, p->value, n);
    if (p->type == C_PREF_TEXT && max > 0) ((char *)out)[n < max ? n : max - 1] = 0;
    if (type) *type = p->type;
    return n;
}

i64 prefs_get_int(const char *key, i64 fallback) {
    i64 v = 0;
    int t;
    if (prefs_get(key, &t, &v, 8) != 8 || t == C_PREF_TEXT) return fallback;
    return v;
}

int prefs_set(const char *key, int type, const void *value, int len) {
    Pref *p = pref_find(key);
    int kl = (int)strlen(key);
    if (kl == 0 || kl > 47 || len < 0 || len > PREF_VALUE_MAX) return -C_EINVAL;
    if (type == 0) {                                   /* delete */
        if (!p) return 0;
        *p = prefs[--pref_count];
        save();
        return 0;
    }
    if (type < C_PREF_BOOL || type > C_PREF_TEXT) return -C_EINVAL;
    if (type != C_PREF_TEXT) len = 8;
    if (!p) {
        if (pref_count >= PREFS_MAX) return -C_ENOSPC;
        p = &prefs[pref_count++];
        memset(p, 0, sizeof(*p));
        memcpy(p->key, key, kl);
    } else if (p->type == type && p->len == len && !memcmp(p->value, value, len)) return 0;   /* unchanged */
    p->type = (u8)type;
    p->len = (u16)len;
    memcpy(p->value, value, len);
    save();
    return 0;
}

void prefs_set_int(const char *key, int type, i64 value) { prefs_set(key, type, &value, 8); }

int prefs_entry(int index, char *key, int *type) {
    if (index < 0 || index >= pref_count) return -C_ENOENT;
    memcpy(key, prefs[index].key, 48);
    *type = prefs[index].type;
    return 0;
}

void prefs_reset(void) {
    pref_count = 0;
    save();
    klog("Settings: back to the start values");
}

/* --- Local time ------------------------------------------------------------ */
static i64 days_from_civil(int y, int m, int d) {
    if (m <= 2) { y--; m += 12; }
    return 365 * (i64)y + y / 4 - y / 100 + y / 400 + (153 * (m - 3) + 2) / 5 + d - 719469;
}

i64 time_seconds(const Time *t) {
    return days_from_civil(t->year, t->month, t->day) * 86400 + t->hour * 3600 + t->minute * 60 + t->second;
}

void seconds_time(i64 s, Time *t) {
    i64 z = (s >= 0 ? s : s - 86399) / 86400, era, yy;
    u64 doe, yoe, doy, mp;
    i64 rest = s - z * 86400;
    t->hour = (int)(rest / 3600); t->minute = (int)(rest / 60 % 60); t->second = (int)(rest % 60);
    z += 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = (u64)(z - era * 146097);
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    yy = (i64)yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    t->day = (int)(doy - (153 * mp + 2) / 5 + 1);
    t->month = (int)(mp < 10 ? mp + 3 : mp - 9);
    t->year = (int)(yy + (t->month <= 2));
}

int weekday(const Time *t) { return (int)((days_from_civil(t->year, t->month, t->day) % 7 + 11) % 7); }

static int sunday_of(int y, int m, int nth) {   /* nth Sunday (1, 2) or the last one (0) */
    Time t = {y, m, 1, 0, 0, 0};
    int first = 1 + (7 - weekday(&t)) % 7, d;
    if (nth) return first + 7 * (nth - 1);
    for (d = first; d + 7 <= (m == 3 || m == 10 ? 31 : 30); d += 7) ;
    return d;
}

static int summer_time(int rule, i64 utc, i64 offset) {
    Time t, a = {0, 0, 0, 0, 0, 0}, b = a;
    seconds_time(utc, &t);
    if (rule == 1) {                            /* Europe: last Sunday of March 01:00 UTC .. last Sunday of October */
        a.year = b.year = t.year; a.month = 3; b.month = 10; a.hour = b.hour = 1;
        a.day = sunday_of(t.year, 3, 0); b.day = sunday_of(t.year, 10, 0);
        return utc >= time_seconds(&a) && utc < time_seconds(&b);
    }
    if (rule == 2) {                            /* USA: 2nd Sunday of March 2:00 .. 1st Sunday of November 2:00 (local) */
        a.year = b.year = t.year; a.month = 3; b.month = 11; a.hour = 2; b.hour = 1;
        a.day = sunday_of(t.year, 3, 2); b.day = sunday_of(t.year, 11, 1);
        return utc + offset >= time_seconds(&a) && utc + offset < time_seconds(&b);
    }
    return 0;
}

/* The clock: the PC's own clock (rtc) runs on UTC (system.clock_utc = 1) or on local time like
   Windows does (0); system.clock_fix is how far it is off (set by ntp or date). */
static i64 clock_offset_at(i64 utc) {           /* local time - UTC, in seconds */
    i64 off = prefs_get_int("system.tz_minutes", 0) * 60;
    if (summer_time((int)prefs_get_int("system.tz_dst", 0), utc, off)) off += 3600;
    return off;
}
static i64 clock_rtc_utc(void) {                /* the rtc as UTC, without the fix */
    Time t;
    i64 s;
    rtc_read(&t);
    s = time_seconds(&t);
    if (!prefs_get_int("system.clock_utc", 0)) s -= clock_offset_at(s - prefs_get_int("system.tz_minutes", 0) * 60);
    return s;
}
i64 clock_utc(void) { return clock_rtc_utc() + prefs_get_int("system.clock_fix", 0); }
void clock_set_utc(i64 utc) {
    i64 fix = utc - clock_rtc_utc();
    prefs_set_int("system.clock_fix", C_PREF_INT, fix);
    klog("Clock: set to %ld (UTC), %ld s from the PC's own clock", (long)utc, (long)fix);
}

/* --- Can the clock be trusted? (config/colibri.conf clock_*) ---------------------------------
   A device without a running clock (Pi 5, no battery) starts from the last time it knew
   (system.clock_last, saved every 10 minutes) -- so the time never goes backwards -- and
   counts as "not set" until the time server answers (a PC too: its own clock may be off).
   After that first answer in a run, a time server (netd)
   may move the clock only a little (clock_max_jump): a big jump is what someone faking
   the time would do (to make old keys or messages look new). sudo (ntp set, date) may. */
static int clock_synced;
void clock_boot(void) {
    if (rtc_kept()) return;            /* its own clock may be off: the first time server answer counts */
    prefs_set_int("system.clock_fix", C_PREF_INT, 0);          /* that fix was for the last start */
    rtc_set_floor(prefs_get_int("system.clock_last", 0));
    klog("Clock: no clock that runs without power -- starting from the last known time, waiting for the time server");
}
void clock_service(void) {
    static u64 next;
    if (ticks < next) return;
    next = ticks + 600000;
    if (clock_synced) prefs_set_int("system.clock_last", C_PREF_INT, clock_utc());
}
int clock_set_checked(i64 utc, int by_service) {
    i64 now = clock_utc(), jump = utc - now;
    if (jump < 0) jump = -jump;
    if (by_service && utc < prefs_get_int("system.clock_last", 0) - 60) {
        klog("Clock: REFUSED -- the time server says %ld, earlier than the last known time (faked?)", (long)utc);
        if (CFG_CLOCK_JUMP_LOCKDOWN) nls_lock("the time server gave a time earlier than the last known one");
        return -1;
    }
    if (by_service && prefs_get_int("system.clock_last", 0) > 0 &&
        utc > prefs_get_int("system.clock_last", 0) + (i64)CFG_CLOCK_MAX_AHEAD_DAYS * 86400) {
        klog("Clock: REFUSED -- the time server says %ld, more than %d days after the last known time (faked?)", (long)utc, CFG_CLOCK_MAX_AHEAD_DAYS);
        if (CFG_CLOCK_JUMP_LOCKDOWN) nls_lock("the time server gave a time far in the future");
        return -1;
    }
    if (by_service && clock_synced && jump > CFG_CLOCK_MAX_JUMP) {
        klog("Clock: REFUSED -- the time server wants a jump of %ld s (more than clock_max_jump %d s: faked?)", (long)jump, CFG_CLOCK_MAX_JUMP);
        if (CFG_CLOCK_JUMP_LOCKDOWN) nls_lock("the time server tried to move the clock by a lot");
        return -1;
    }
    clock_set_utc(utc);
    clock_synced = 1;
    prefs_set_int("system.clock_last", C_PREF_INT, utc);
    return 0;
}
void clock_read(Time *t) {                      /* local time */
    i64 s = clock_utc();
    seconds_time(s + clock_offset_at(s), t);
}

void prefs_load(void) {
    static Pref tmp[PREFS_MAX];
    const char *files[2] = {PREFS_FILE, PREFS_BACKUP};
    int best = -1;
    for (int f = 0; f < 2; f++) {
        Node *n = node_find_trusted(files[f]);
        int count;
        u32 gen;
        if (!n || !parse(n->data, n->size, tmp, &count, &gen)) {
            if (n) klog("Settings: %s is damaged", files[f]);
            continue;
        }
        if (best < 0 || gen > pref_generation) {
            memcpy(prefs, tmp, sizeof(Pref) * count);
            pref_count = count;
            pref_generation = gen;
            best = f;
        }
    }
    if (best >= 0) klog("Settings: %d values (%s)", pref_count, best ? "from the safety copy" : "ok");
}

/* --- For programs (syscalls) --------------------------------------------------------
   "name" -> "<program>.name"; a key with a dot is used as it is */
static void full_key(const char *proc, const char *key, char *out) {
    int dot = 0;
    for (const char *p = key; *p; p++) if (*p == '.') dot = 1;
    if (dot) format(out, 48, "%s", key);
    else format(out, 48, "%s.%s", proc, key);
}

static int own_key(const char *proc, const char *full) {
    int n = (int)strlen(proc);
    return !memcmp(full, proc, n) && full[n] == '.';
}

i64 prefs_syscall_get(const char *proc, const char *key, void *buf, int max) {
    char k[48];
    int type, n;
    full_key(proc, key, k);
    n = prefs_get(k, &type, buf, max);
    return n < 0 ? n : type;
}

i64 prefs_syscall_set(const char *proc, int sudo, const char *key, int type, const void *buf, int len) {
    char k[48];
    full_key(proc, key, k);
    if (!own_key(proc, k) && !sudo) return -C_EPERM;
    if (!strcmp(k, "system.pw_fails") || !strcmp(k, "system.pw_rescue_fails") || !strcmp(k, "system.pw_wait_until") || !strcmp(k, "system.pw_wait_left") ||
        !strcmp(k, "system.clock_last") || !strcmp(k, "system.clock_fix"))
        return -C_EPERM;                                /* the wrong-password count: only the kernel (sudo.c) writes it */
    return prefs_set(k, type, buf, len);
}
