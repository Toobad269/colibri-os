#pragma once
#if defined(__aarch64__)
typedef long jmp_buf[22];       /* x19..x30, sp, d8..d15 */
#else
typedef long jmp_buf[8];
#endif
int setjmp(jmp_buf);
_Noreturn void longjmp(jmp_buf, int);
