/*
 * (C) 2025-2026 Dennis van der Boon
 */

/* const char*, not STRPTR: every caller passes a string literal, and STRPTR is
 * unsigned char* -- which made each of those a -Wpointer-sign warning. The
 * RawDoFmt call inside casts once instead. */
void kprintf(const char* format, ...);

#ifdef DEBUG
#define D(x) do { kprintf x; } while (0)
#else
#define D(x) do { } while (0)
#endif

#define E(x) do { kprintf x; } while (0)

/* E() for a failure that can recur every frame. Unconditional like E(), but
 * each call site keeps its own counter and goes quiet after three -- a
 * persistent refusal to submit would otherwise fill the serial line, which is
 * why these were D() before and invisible. */
#define E_FEW(x) do { static int s_e_few = 0; if (s_e_few++ < 3) kprintf x; } while (0)
