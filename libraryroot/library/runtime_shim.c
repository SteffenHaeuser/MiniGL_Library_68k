/* Minimal freestanding runtime for minigl.library.
 *
 * PiStorm3D's current libmgl.a was built as application code and therefore
 * references a small libc surface. Pulling a normal program C runtime into a
 * resident Amiga library also pulls startup/exit state, which is incorrect.
 * These implementations cover rendering-critical allocation and memory
 * operations. Console/file stdio is deliberately reduced; rebuild libmgl.a
 * without debug stdio later for a production release.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <dos/dos.h>
#include <stdarg.h>
#include <stddef.h>
#include "debug_output.h"

struct MiniGLAllocHeader
{
    ULONG total;
};

typedef void FILE;

#if 1
char *strncpy(char *dest, const char *src, size_t n)
{
    char *result = dest;

    while (n != 0 && *src != '\0')
    {
        *dest++ = *src++;
        --n;
    }

    while (n != 0)
    {
        *dest++ = '\0';
        --n;
    }

    return result;
}
#endif

void *malloc(size_t size)
{
    struct MiniGLAllocHeader *h;
    ULONG total;
    if (!size) size = 1;
    if (size > 0x7ffffff0UL) return 0;
    total = (ULONG)size + (ULONG)sizeof(*h);
    h = (struct MiniGLAllocHeader *)AllocMem(total, MEMF_PUBLIC);
    if (!h) return 0;
    h->total = total;
    return (void *)(h + 1);
}

void free(void *ptr)
{
    struct MiniGLAllocHeader *h;
    if (!ptr) return;
    h = ((struct MiniGLAllocHeader *)ptr) - 1;
    FreeMem(h, h->total);
}

/* MiniGLV3D V30 grows its display lists and the wireframe edge buffer with
 * realloc (dlist.c, draw.c). The header above already records the block's
 * size, so the old contents can be carried over without asking exec.
 * realloc(NULL, n) is malloc(n); realloc(p, 0) frees p and returns NULL; a
 * failed growth leaves the old block untouched, as C requires. */
void *realloc(void *ptr, size_t size)
{
    struct MiniGLAllocHeader *h;
    size_t old;
    void *p;

    if (!ptr)
        return malloc(size);
    if (!size) {
        free(ptr);
        return 0;
    }
    h = ((struct MiniGLAllocHeader *)ptr) - 1;
    old = (size_t)(h->total - (ULONG)sizeof(*h));
    if (size <= old)
        return ptr;
    p = malloc(size);
    if (!p)
        return 0;
    CopyMem(ptr, p, (ULONG)old);
    free(ptr);
    return p;
}

void *calloc(size_t count, size_t size)
{
    size_t total;
    void *p;
    if (count && size > ((size_t)-1) / count) return 0;
    total = count * size;
    p = malloc(total);
    if (p) {
        unsigned char *d = (unsigned char *)p;
        size_t i;
        for (i = 0; i < total; ++i) d[i] = 0;
    }
    return p;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    if (d < s) while (n--) *d++ = *s++;
    else if (d > s) { d += n; s += n; while (n--) *--d = *--s; }
    return dst;
}

void *memset(void *dst, int value, size_t n)
{
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = (unsigned char)value;
    return dst;
}

int puts(const char *s)
{
    if (s) dbg_puts(s);
    dbg_newline();
    return 0;
}

int putchar(int c)
{
    char b[2]; b[0] = (char)c; b[1] = 0; dbg_puts(b); return c;
}

int printf(const char *fmt, ...)
{
    /* Keep error paths visible without depending on a process stdio runtime. */
    if (fmt) dbg_puts(fmt);
    return 0;
}

int fprintf(FILE *stream, const char *fmt, ...)
{
    (void)stream;
    if (fmt) dbg_puts(fmt);
    return 0;
}

int vsprintf(char *dst, const char *fmt, va_list ap)
{
    (void)fmt; (void)ap;
    if (dst) *dst = 0;
    return 0;
}

FILE *fopen(const char *name, const char *mode)
{
    (void)name; (void)mode; return 0;
}

int fclose(FILE *stream)
{
    (void)stream; return 0;
}

size_t fwrite(const void *ptr, size_t size, size_t count, FILE *stream)
{
    (void)ptr; (void)size; (void)count; (void)stream; return 0;
}

/* GLUT (MiniGLV3D V30 glut.c) parses glutGameModeString with strtol. Base 0
 * (0x / 0 prefixes), 2..36, optional sign and leading white space; no
 * overflow clamping (the strings it reads are screen sizes). */
long strtol(const char *s, char **end, int base)
{
    const char *p = s;
    long v = 0;
    int neg = 0, any = 0, d;

    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\f' || *p == '\v')
        p++;
    if (*p == '+' || *p == '-')
        neg = (*p++ == '-');
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        p += 2;
        base = 16;
    } else if (base == 0) {
        base = (p[0] == '0') ? 8 : 10;
    }
    for (;; p++) {
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'z') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'Z') d = *p - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d;
        any = 1;
    }
    if (end)
        *end = (char *)(any ? p : s);
    return neg ? -v : v;
}

/* A resident library has no process to end and no exit chain to run: GLUT's
 * atexit(mglglut_Cleanup) is accepted and ignored (glut.c resets its own
 * state in GLUTInit for exactly that reason), and exit() -- reached only when
 * GLUTInit's MGLInit fails, which cannot happen once LibOpen's own MGLInit has
 * succeeded -- halts the calling task for good, since returning from a
 * function declared noreturn is undefined and there is nothing to return to.
 * A CTRL-C cannot end it either: the task is inside the library. */
int atexit(void (*fn)(void))
{
    (void)fn;
    return 0;
}

void exit(int code)
{
    (void)code;
    dbg_puts("[minigl.library] exit() called inside the library -- task halted, reboot to recover");
    dbg_newline();
    for (;;)
        Wait(0);
}
