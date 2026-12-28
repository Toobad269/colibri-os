/* Colibri Lite -- basics that every part of the kernel needs. */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t i8;
typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;

#define VERSION "0.15.5.8"  /* kept in step with the VERSION file (and CHANGELOG.md) */
#define PAGE_SIZE 4096ull

/* The processor's own part: port I/O (PC), interrupts on/off, the register
   frame (Frame), page table bits ... (kernel/arch/<processor>/arch.h) */
#include "arch.h"

/* --- Memory and strings -------------------------------------------------- */
void *memset(void *dst, int value, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
const char *strstr(const char *hay, const char *needle);

/* Small printf: %d %u %x %X %s %c %p, with width and 0, e.g. %08x;
   %d/%u/%x read an int unless an 'l' is given (%ld, %lu, %lx). */
int vformat(char *out, int max, const char *f, va_list va);
int format(char *out, int max, const char *f, ...);
int format_add(char *out, int max, int n, const char *f, ...);
int lower(int c);                                   /* 'A'..'Z' -> 'a'..'z', the rest stays */
int same_name(const char *a, const char *b);        /* equal, case does not matter (like on the stick) */   /* append to out[n..]; returns the new length */

/* Kernel log: goes to the serial port (visible in the emulator)
   and into a ring buffer in memory. */
void klog(const char *f, ...);
extern void (*klog_hook)(const char *line);   /* also show each line elsewhere (the Pi: on the screen while starting) */

/* --- Kernel parts -------------------------------------------------------- */
int panic_frame(Frame *f);          /* crash screen for a CPU exception; 1 = repaired, go on */
void panic(const char *reason);     /* crash screen with a text */
int klog_read(char *out, int max);  /* newest part of the log */
u64 klog_size(void);               /* grows with every line */

extern volatile u64 ticks;          /* milliseconds since boot */
void ticks_update(void);            /* catch ticks up with the processor counter */
