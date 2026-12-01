#include <exec/types.h>
#include <exec/execbase.h>
#include <exec/resident.h>
#include <exec/libraries.h>
#include <proto/exec.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <proto/dos.h>
#include <intuition/intuitionbase.h>
#include <graphics/gfxbase.h>

#include "minigl_library.h"

#define MINIGL_LIBRARY_BUILD 1
#include <libraries/minigl_dispatch.h>
#include "debug_output.h"
#include "context_access.h"

/* Compiler-neutral spelling for Amiga library lifecycle register arguments. */
#if defined(__VBCC__) || defined(MINIGL_VBCC_LIBRARY)
#define MINIGL_REGARG(reg, type, name) __reg(reg) type name
#define MINIGL_COMPILER_ID "vbcc"
#elif defined(__GNUC__)
#define MINIGL_REGARG(reg, type, name) register type name __asm(reg)
#define MINIGL_COMPILER_ID "gcc"
#else
#error Unsupported compiler: define lifecycle register argument syntax
#endif

#if !defined(MINIGL_BACKEND_STUB) && !defined(MINIGL_VBCC_LIBRARY)
#include "math_shim.h"
#endif

#define LIBNAME "minigl.library"
#define VERSION 29
#define REVISION 1
#define MINIGL_STRINGIFY_INNER(value) #value
#define MINIGL_STRINGIFY(value) MINIGL_STRINGIFY_INNER(value)
#ifdef MINIGL_CLASSIC_ORTHO
#define MINIGL_VARIANT_ID ", local ortho optimization"
#else
#define MINIGL_VARIANT_ID ""
#endif

static const char LibName[] = LIBNAME;
#define MINIGL_CONTEXT_ID "single-context direct"

#if defined(MINIGL_BACKEND_STUB)
#define MINIGL_BACKEND_ID "fprintf stub, " MINIGL_CONTEXT_ID
#elif defined(PISTORM3D)
#define MINIGL_BACKEND_ID "PiStorm3D, " MINIGL_CONTEXT_ID
#else
#define MINIGL_BACKEND_ID "classic MiniGL, " MINIGL_CONTEXT_ID
#endif

static const char LibId[] =
    "$VER: minigl.library " MINIGL_STRINGIFY(VERSION) "." MINIGL_STRINGIFY(REVISION)
    " (5.10.2026) " MINIGL_BACKEND_ID ", direct-backend dispatch ABI " MINIGL_COMPILER_ID MINIGL_VARIANT_ID "\r\n";

/* Library bases used by the AmigaOS NDK proto headers. */
struct ExecBase *SysBase = 0;
struct DosLibrary *DOSBase = 0;
#ifdef MINIGL_BACKEND_STUB
struct IntuitionBase *IntuitionBase = 0;
struct GfxBase *GfxBase = 0;
struct Library *UtilityBase = 0;
#else
extern struct IntuitionBase *IntuitionBase;
extern struct GfxBase *GfxBase;
extern struct Library *UtilityBase;
#endif

#ifndef MINIGL_BACKEND_STUB
static BOOL MiniGLInitialized = FALSE;
extern void mglChooseWindowMode(GLboolean flag);
#endif

extern const APTR LibVectors[];
extern const MGLDispatchTable MiniGLDispatchTable;

/*
 * WHOSE THE ONE CONTEXT IS.
 *
 * The library has one current context for every client: the dispatch table's
 * currentContext points at the backend's global mini_CurrentContext, and the
 * SDK's inline calls pass *currentContext to every function. LibClose cleared
 * that pointer on EVERY close, so any program merely opening and closing the
 * library (Herald asking which library is installed) left the running game to
 * call through NULL.
 *
 * The shell now records the context it handed out and the task that made it
 * (ctx_made, ctx_owner), and per task how often it has the library open
 * (opener/opens). LibClose clears the pointer only at the owner's LAST close
 * (a client that exits without mglDeleteContext) or when nobody has the
 * library open any more.
 *
 * Nothing is refused: creates and deletes reach the backend exactly as
 * before, from any task, and a later create simply becomes the record. (A
 * second program's create still replaces the first one's context, as it
 * always did -- refusing it takes more than a record, since an owner that
 * died without closing the library would lock every later program out.) The
 * record is two words, set under Forbid; the backend calls run outside it.
 */
static GLcontext ctx_made = (GLcontext)0;
static struct Task *ctx_owner = 0;

#define OPENERS 32
static struct Task *opener[OPENERS];
static UWORD opens[OPENERS];

#ifdef PISTORM3D
/* After a backend call that made a context (directly or inside GLUT), record
 * it as the calling task's. */
static void NoteMade(GLcontext made)
{
    if (made) {
        Forbid();
        ctx_made = made;
        ctx_owner = FindTask(NULL);
        Permit();
    }
}

/* After a call that may have deleted the context inside the backend (GLUT's
 * game-mode exit and main-loop cleanup clear the pointer themselves). */
static void NoteGoneIfCleared(void)
{
    Forbid();
    if (mini_CurrentContext == (GLcontext)0) {
        ctx_made = (GLcontext)0;
        ctx_owner = 0;
    }
    Permit();
}

/* The wrappers the PiStorm3D dispatch table points at in place of the
 * backend's context makers and its delete. */
extern void *MGLCreateContext(int offx, int offy, int w, int h);
extern void *MGLCreateContextFromID(GLint ID, GLint *w, GLint *h);
extern void *MGLCreateContextFromWindow(struct Window *window);
extern void *MGLCreateContextFromBitMap(struct BitMap *bitmap);
extern void MGLDeleteContext(GLcontext context);
extern int GLUTCreateWindow(const char *title);
extern int GLUTEnterGameMode(void);
extern void GLUTLeaveGameMode(void);
extern void GLUTMainLoop(void);

void *Shell_MGLCreateContext(int offx, int offy, int w, int h)
{
    void *c = MGLCreateContext(offx, offy, w, h);

    NoteMade((GLcontext)c);
    return c;
}

void *Shell_MGLCreateContextFromID(GLint ID, GLint *w, GLint *h)
{
    void *c = MGLCreateContextFromID(ID, w, h);

    NoteMade((GLcontext)c);
    return c;
}

void *Shell_MGLCreateContextFromWindow(struct Window *window)
{
    void *c = MGLCreateContextFromWindow(window);

    NoteMade((GLcontext)c);
    return c;
}

void *Shell_MGLCreateContextFromBitMap(struct BitMap *bitmap)
{
    void *c = MGLCreateContextFromBitMap(bitmap);

    NoteMade((GLcontext)c);
    return c;
}

void Shell_MGLDeleteContext(GLcontext context)
{
    MGLDeleteContext(context);
    Forbid();
    if (context != (GLcontext)0 && context == ctx_made) {
        ctx_made = (GLcontext)0;
        ctx_owner = 0;
    }
    Permit();
}

int Shell_GLUTCreateWindow(const char *title)
{
    int r = GLUTCreateWindow(title);

    if (r)
        NoteMade(mini_CurrentContext);
    return r;
}

int Shell_GLUTEnterGameMode(void)
{
    int r = GLUTEnterGameMode();

    if (r)
        NoteMade(mini_CurrentContext);
    return r;
}

void Shell_GLUTLeaveGameMode(void)
{
    GLUTLeaveGameMode();
    NoteGoneIfCleared();
}

void Shell_GLUTMainLoop(void)
{
    GLUTMainLoop();
    NoteGoneIfCleared();
}
#endif

static const MGLDispatchTable *LibGetDispatchTable(void)
{
    return &MiniGLDispatchTable;
}
static BPTR LibExpunge(MINIGL_REGARG("a6", struct MiniGLLibrary *, base));

static struct MiniGLLibrary *LibInit(
    MINIGL_REGARG("d0", struct MiniGLLibrary *, base),
    MINIGL_REGARG("a0", BPTR, seglist),
    MINIGL_REGARG("a6", struct ExecBase *, sysbase))
{
    SysBase = sysbase;

    /*
     * Initialize the standard Library fields directly.
     * This avoids vbcc problems with offsetof()/OFFSET() in
     * the resident autoinit data table.
     */
    base->lib.lib_Node.ln_Type = NT_LIBRARY;
    base->lib.lib_Node.ln_Name = (char *)LibName;
    base->lib.lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    base->lib.lib_Version = VERSION;
    base->lib.lib_Revision = REVISION;
    base->lib.lib_IdString = (char *)LibId;

    base->segList = seglist;
    InitSemaphore(&base->lock);
#ifdef PISTORM3D
    /* LibOpen runs MGLInit once and LibExpunge MGLTerm: nothing inside the
     * backend may terminate for the library (GLUT's teardown, glut.c). */
    {
        extern GLboolean mglv3d_SharedLibrary;

        mglv3d_SharedLibrary = GL_TRUE;
    }
#endif

    DOSBase = (struct DosLibrary *)OpenLibrary("dos.library", 37);
    if (!DOSBase)
        return 0;

#if !defined(MINIGL_BACKEND_STUB) && !defined(MINIGL_VBCC_LIBRARY)
    if (!MiniGL_OpenMathLibrary()) {
        struct Library *dos = (struct Library *)DOSBase;
        DOSBase = 0;
        CloseLibrary(dos);
        return 0;
    }
#endif

    dbg_puts("[minigl.library] context mode: global-direct");
    dbg_newline();

    return base;
}

static struct MiniGLLibrary *LibOpen(
    MINIGL_REGARG("a6", struct MiniGLLibrary *, base))
{
#ifndef MINIGL_BACKEND_STUB
    if (!MiniGLInitialized) {
        if (MGLInit() == GL_FALSE)
            return 0;

        MiniGLInitialized = TRUE;
    }
#else
    dbg_puts("[minigl.library stub] LibOpen");
    dbg_newline();
#endif

#ifndef MINIGL_BACKEND_STUB
    /*
     * The static MiniGL build gets fresh file-static defaults on every
     * process start. A resident shared library does not: backend globals
     * survive while the library remains resident after the last CloseLibrary().
     * Restore the documented default for a new client session so a previous
     * caller of mglChooseWindowMode(GL_TRUE) cannot leave the next application
     * stuck in windowed mode. Do this only on the 0 -> 1 open transition so an
     * additional concurrent opener cannot change an active client's setting.
     */
    if (base->lib.lib_OpenCnt == 0)
        mglChooseWindowMode(GL_FALSE);
#endif

    /* Per-task opens (LibOpen and LibClose run under Forbid). A task beyond
     * the table is not counted, so its first close counts as its last. */
    {
        struct Task *me = FindTask(NULL);
        ULONG i, free_slot = OPENERS;

        for (i = 0; i < OPENERS; i++) {
            if (opener[i] == me)
                break;
            if (opener[i] == 0 && free_slot == OPENERS)
                free_slot = i;
        }
        if (i == OPENERS)
            i = free_slot;
        if (i < OPENERS) {
            opener[i] = me;
            opens[i]++;
        }
    }

    base->lib.lib_OpenCnt++;
    base->lib.lib_Flags &= (UBYTE)~LIBF_DELEXP;

    return base;
}

static BPTR LibClose(
    MINIGL_REGARG("a6", struct MiniGLLibrary *, base))
{
    BPTR seg = 0;

    struct Task *me = FindTask(NULL);
    BOOL last = TRUE;
    ULONG i;

    if (base->lib.lib_OpenCnt)
        base->lib.lib_OpenCnt--;

    for (i = 0; i < OPENERS; i++) {
        if (opener[i] == me) {
            if (opens[i] > 1) {
                opens[i]--;
                last = FALSE;
            } else {
                opens[i] = 0;
                opener[i] = 0;
            }
            break;
        }
    }

    /*
     * Single-current-context library: do not retain a stale backend
     * context -- but only the OWNER's last close makes it stale (a client
     * that exits without mglDeleteContext; the context itself is not freed
     * here, under Forbid). Any other client closing, a library probe
     * included, leaves the owner's pointer alone. With nobody left, the
     * pointer goes whoever made it. (LibClose runs under Forbid, which is
     * what the record's own updates take.)
     */
    if ((last && ctx_owner == me) || base->lib.lib_OpenCnt == 0) {
        mini_CurrentContext = (GLcontext)0;
        ctx_made = (GLcontext)0;
        ctx_owner = 0;
    }

    if (!base->lib.lib_OpenCnt &&
        (base->lib.lib_Flags & LIBF_DELEXP))
    {
        seg = LibExpunge(base);
    }

    return seg;
}

static BPTR LibExpunge(
    MINIGL_REGARG("a6", struct MiniGLLibrary *, base))
{
    BPTR seg;
    ULONG size;
    UBYTE *mem;

    if (base->lib.lib_OpenCnt) {
        base->lib.lib_Flags |= LIBF_DELEXP;
        return 0;
    }

    seg = base->segList;

    Remove((struct Node *)base);

    mini_CurrentContext = (GLcontext)0;

#ifndef MINIGL_BACKEND_STUB
    if (MiniGLInitialized) {
        MGLTerm();
        MiniGLInitialized = FALSE;
    }

#if !defined(MINIGL_VBCC_LIBRARY)
    MiniGL_CloseMathLibrary();
#endif
#endif

    if (DOSBase) {
        struct Library *dos = (struct Library *)DOSBase;
        DOSBase = 0;
        CloseLibrary(dos);
    }

    size = base->lib.lib_NegSize + base->lib.lib_PosSize;
    mem = (UBYTE *)base - base->lib.lib_NegSize;

    FreeMem(mem, size);

    return seg;
}

static ULONG LibReserved(void)
{
    return 0;
}

const APTR LibVectors[] = {
    (APTR)LibOpen,
    (APTR)LibClose,
    (APTR)LibExpunge,
    (APTR)LibReserved,

    /* -30: the only public API vector. All GL/MGL calls use this table. */
    (APTR)LibGetDispatchTable,

    (APTR)-1
};

/*
 * No autoinit data initializer table.
 * LibInit() initializes the struct Library fields itself.
 */
static const struct {
    ULONG size;
    const APTR *vectors;
    const ULONG *data;
    APTR init;
} InitTable = {
    sizeof(struct MiniGLLibrary),
    LibVectors,
    0,
    (APTR)LibInit
};

const struct Resident ROMTag = {
    RTC_MATCHWORD,
    (struct Resident *)&ROMTag,
    (APTR)(&ROMTag + 1),
    RTF_AUTOINIT,
    VERSION,
    NT_LIBRARY,
    0,
    (char *)LibName,
    (char *)LibId,
    (APTR)&InitTable
};
