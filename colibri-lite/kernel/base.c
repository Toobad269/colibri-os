/* Colibri Lite -- small helpers: copying memory, formatting text, log.
   (Serial port and the mainboard clock: kernel/arch/<processor>/.) */
#include "kernel.h"

void *memset(void *dst, int value, size_t n) {
    u8 *d = dst;
    if (n >= 16 && !((u64)d & 7)) {
        u64 v = (u8)value * 0x0101010101010101ull, *d8 = (u64 *)d;
        while (n >= 8) { *d8++ = v; n -= 8; }
        d = (u8 *)d8;
    }
    while (n--) *d++ = (u8)value;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    arch_copy(dst, src, n);
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    u8 *d = dst;
    const u8 *s = src;
    if (d < s || d >= s + n) { while (n--) *d++ = *s++; }
    else { d += n; s += n; while (n--) *--d = *--s; }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const u8 *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return *x - *y;
    return 0;
}

size_t strlen(const char *s) { const char *p = s; while (*p) p++; return p - s; }
const char *strstr(const char *hay, const char *needle) {
    for (; *hay; hay++) {
        const char *a = hay, *b = needle;
        while (*a && *b && *a == *b) { a++; b++; }
        if (!*b) return hay;
    }
    return *needle ? 0 : hay;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (u8)*a - (u8)*b;
}

/* --- Formatting -------------------------------------------------------- */
int vformat(char *out, int max, const char *f, va_list va) {
    int n = 0;
/* c is read exactly once, also when the text is already full: "EMIT(*s++)"
   must move on, or a cut-off %s would loop for ever */
#define EMIT(c) do { char c_ = (c); if (n < max - 1) out[n] = c_; n++; } while (0)
    while (*f) {
        char buf[24];
        int width = 0, zero = 0, is_long = 0, k = 0, minus = 0;
        u64 v;
        const char *s;
        if (*f != '%') { EMIT(*f++); continue; }
        f++;
        if (*f == '-') { minus = 1; f++; }
        if (*f == '0') { zero = 1; f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        while (*f == 'l') { is_long = 1; f++; }
        switch (*f) {
        case 'd': {
            i64 sv = is_long ? va_arg(va, i64) : (i64)va_arg(va, int);
            int neg = sv < 0;
            v = neg ? -(u64)sv : (u64)sv;
            do { buf[k++] = '0' + v % 10; v /= 10; } while (v);
            if (neg) buf[k++] = '-';
            goto output;
        }
        case 'u':
            v = is_long ? va_arg(va, u64) : (u64)va_arg(va, unsigned);
            do { buf[k++] = '0' + v % 10; v /= 10; } while (v);
            goto output;
        case 'x': case 'X': case 'p':
            v = (is_long || *f == 'p') ? va_arg(va, u64) : (u64)va_arg(va, unsigned);
            do { buf[k++] = "0123456789abcdef0123456789ABCDEF"[(v & 15) + (*f == 'X' ? 16 : 0)]; v >>= 4; } while (v);
            if (*f == 'p') { while (k < 16) buf[k++] = '0'; }
        output:
            if (!minus) while (k < width) { EMIT(zero ? '0' : ' '); width--; }
            { int b = k; while (k) EMIT(buf[--k]); if (minus) while (b++ < width) EMIT(' '); }
            break;
        case 's':
            s = va_arg(va, const char *);
            if (!s) s = "(null)";
            k = strlen(s);
            if (!minus) while (k < width--) EMIT(' ');
            while (*s) EMIT(*s++);
            if (minus) while (k++ < width) EMIT(' ');
            break;
        case 'c': EMIT((char)va_arg(va, int)); break;
        case '%': EMIT('%'); break;
        default: EMIT('?'); break;
        }
        if (*f) f++;
    }
    if (max > 0) out[n < max ? n : max - 1] = 0;
    return n;
#undef EMIT
}

int format(char *out, int max, const char *f, ...) {
    va_list va;
    int n;
    va_start(va, f);
    n = vformat(out, max, f, va);
    va_end(va);
    return n;
}

/* add to text being built: out[n..]; returns the new length (never past max - 1) */
int format_add(char *out, int max, int n, const char *f, ...) {
    va_list va;
    if (n >= max - 1) return n;
    va_start(va, f);
    n += vformat(out + n, max - n, f, va);
    va_end(va);
    return n < max ? n : max - 1;
}

/* --- Log ---------------------------------------------------------------- */
#define LOG_SIZE 16384
static char log_ring[LOG_SIZE];
static u64 log_pos;
void (*klog_hook)(const char *line);

void klog(const char *f, ...) {
    char line[256];
    va_list va;
    int i, n;
    u64 t;
    ticks_update();
    t = ticks;
    n = format(line, 32, "[%5lu.%03lu] ", t / 1000, t % 1000);
    va_start(va, f);
    vformat(line + n, sizeof(line) - n - 1, f, va);
    va_end(va);
    for (i = 0; line[i]; i++) {
        log_ring[log_pos++ % LOG_SIZE] = line[i];
        if (line[i] == '\n') serial_putc('\r');
        serial_putc(line[i]);
    }
    log_ring[log_pos++ % LOG_SIZE] = '\n';
    serial_putc('\r');
    serial_putc('\n');
    if (klog_hook) klog_hook(line);
}

u64 klog_size(void) { return log_pos; }

/* The newest part of the log, at most max-1 characters */
int klog_read(char *out, int max) {
    u64 n = log_pos < LOG_SIZE ? log_pos : LOG_SIZE, i;
    if ((u64)max - 1 < n) n = max - 1;
    for (i = 0; i < n; i++) out[i] = log_ring[(log_pos - n + i) % LOG_SIZE];
    out[n] = 0;
    return (int)n;
}

int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int same_name(const char *a, const char *b) {
    while (*a && lower(*a) == lower(*b)) { a++; b++; }
    return !*a && !*b;
}
