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
#ifdef PISTORM3D
#define MINIGL_CONTEXT_ID "several contexts"
#else
#define MINIGL_CONTEXT_ID "single-context direct"
#endif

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

#ifdef PISTORM3D
/*
 * SEVERAL PROGRAMS AT ONCE (the PiStorm3D build).
 *
 * The SDK's inline calls pass *currentContext to every GL function, from the
 * table LibGetDispatchTable handed the program, and the makers' inlines store
 * the new context there. One table for everyone made that one pointer for
 * everyone -- the backend's mini_CurrentContext -- so a second program's
 * create replaced the first one's context under it, and a program without a
 * context of its own (a refused or failed create, or one that had deleted its
 * own) drew into, and at its exit deleted, the running program's. Now, as in
 * RadeonGL's shell:
 *
 *   - every task that opens the library gets its OWN table, whose
 *     currentContext is its OWN slot (slot_ctx), always;
 *   - a table is DIRECT (a copy of the backend's own table: no lock, no work
 *     per call) only while it holds the one live context; every other table
 *     is WRAPPED: each slot goes through a generated wrapper
 *     (dispatch_wrappers.c, tools/gen_dispatch_wrappers.py) that holds the
 *     library lock for the call, makes the call's context the backend's
 *     mini_CurrentContext (GLU, GLUT and some backend paths read it) and runs
 *     the backend's mglv3d_ContextSwitch when another context ran last. A call
 *     that carries no live context (NULL, a stale pointer, a forgotten
 *     context) is not made. So a program alone pays nothing, and with two or
 *     more contexts every table is wrapped;
 *   - the makers, the delete and GLUT's window and game-mode makers are not
 *     wrapped: they take the lock themselves, for at most five seconds (a
 *     program that crashed inside the library holds it for good), and refuse
 *     rather than hang;
 *   - every context is recorded (rec_ctx) with the task that made it
 *     (rec_owner). The record says what a live context is; the owner matters
 *     only at that task's last close. Nothing is refused for being another
 *     task's: the context a call carries comes from the caller's own table,
 *     and a program may make and delete its context in different tasks.
 *
 * A task's LAST close FORGETS the contexts it made (a client that exits
 * without mglDeleteContext): they leak, as they always did -- nothing is torn
 * down here, under Forbid -- but stay recorded as forgotten, and in the slots
 * of other tables that hold them: nothing runs on one any more, and when the
 * task that made it was not the one whose table holds it (a subtask that
 * opened the library itself), its program's own mglDeleteContext still frees
 * it. The closing task's own slot is emptied. Any other close, a library probe's
 * included, leaves the running programs alone. The switch back to the direct
 * table after such a close waits for the next call that takes the lock, since
 * a task suspended inside a locked call may be using the backend state the
 * switch changes.
 *
 * GLUT KEEPS ONE SET OF STATE for the whole library, and its main loop and
 * teardown run outside the lock on mini_CurrentContext. So a GLUT program
 * runs alone, as it always had to: its window (or game mode) is refused while
 * another context lives, and another program's context is refused while the
 * GLUT context lives; while it lives, GLUT's state setters and its main loop
 * are only the GLUT program's own. MGLMainLoop is called outside the lock (it
 * runs the program's whole loop) and takes it around its own flushes through
 * the backend's mglv3d_LoopGuard; MGLUnlockDisplay is called outside it too,
 * so a program can release a bitmap lock another program's locked call is
 * waiting for.
 *
 * Not covered: calls without a context argument (GLU, GLUT drawing, the
 * mglChoose* setters) take the calling task's context -- its own table's, or
 * for a task without one, the context of its last call (a drawing subtask) --
 * and are skipped when it has none; the mglChoose* requests are library-wide
 * (they apply to the next context made, and a delete resets them). A
 * suspended program that never closed the library keeps its contexts live
 * (and a GLUT one keeps every other program's create refused) until reboot.
 * Before a second context is made the maker waits until the first context's
 * task has come through a wrapper -- half a second at most, since a program
 * making no GL call is in none; a direct call still running after that would
 * overlap.
 */
static struct SignalSemaphore ctx_lock;       /* the library lock */

#define OPENERS 32
static struct Task *opener[OPENERS];
static UWORD opens[OPENERS];

#define CONTEXTS 32
static GLcontext rec_ctx[CONTEXTS];
static struct Task *rec_owner[CONTEXTS];
static BOOL rec_live[CONTEXTS];               /* FALSE: forgotten at its task's last close */
static int s_ncontexts = 0;                   /* live contexts */
static GLcontext s_glut_ctx = (GLcontext)0;   /* the GLUT context, while it lives */
static MGLDispatchTable s_wrapped;            /* the wrappers; makers and delete the shell's own */
static MGLDispatchTable *table[OPENERS];      /* each task's own table */
static BOOL direct[OPENERS];                  /* that table is a copy of the backend's */
static GLcontext slot_ctx[OPENERS];           /* each table's current context */
static GLcontext s_running = (GLcontext)0;    /* whose state the backend's globals hold */
static BOOL s_multi = FALSE;                  /* two or more live contexts: all wrapped */
static BOOL s_single_due = FALSE;             /* back to direct at the next locked call */
static BOOL s_retable_due = FALSE;            /* a subtask's create: retable at the next locked call */
static struct Task * volatile s_wait_task = 0; /* BeforeMake waits for this task's entry */

/* The context of each task's last call, for calls without a context argument
 * from a task that has no table of its own (a program's drawing subtask). */
#define TASKCACHE 8
static struct Task *cache_task[TASKCACHE];
static GLcontext cache_ctx[TASKCACHE];
static int cache_next = 0;

extern void mglv3d_ContextSwitch(GLcontext from, GLcontext to);
extern int (*mglv3d_LoopGuard)(GLcontext context, int enter);
extern void Sh_FillWrapped(MGLDispatchTable *t);

static int RecFind(GLcontext c)
{
    int k;

    if (c == (GLcontext)0)
        return -1;
    for (k = 0; k < CONTEXTS; k++)
        if (rec_ctx[k] == c)
            return k;
    return -1;
}

static BOOL IsLive(GLcontext c)
{
    int k = RecFind(c);

    return (BOOL)(k >= 0 && rec_live[k]);
}

/* The calling task's opener slot, or OPENERS. */
static ULONG TaskSlot(struct Task *me)
{
    ULONG i;

    for (i = 0; i < OPENERS; i++)
        if (opener[i] == me)
            break;
    return i;
}

/* Under the lock: remember the context of this task's call. */
static void CacheNote(struct Task *me, GLcontext c)
{
    int n;

    for (n = 0; n < TASKCACHE; n++)
        if (cache_task[n] == me) {
            cache_ctx[n] = c;
            return;
        }
    cache_task[cache_next] = me;
    cache_ctx[cache_next] = c;
    cache_next = (cache_next + 1) % TASKCACHE;
}

/* The one live context, or NULL. */
static GLcontext OneLive(void)
{
    GLcontext one = (GLcontext)0;
    int k;

    for (k = 0; k < CONTEXTS; k++)
        if (rec_ctx[k] != (GLcontext)0 && rec_live[k])
            one = rec_ctx[k];
    return one;
}

/* Under Forbid: every table to the form the library stands at -- direct only
 * for the table that holds the one live context, wrapped for the rest. */
static void Retable(void)
{
    GLcontext one = s_multi ? (GLcontext)0 : OneLive();
    BOOL want;
    ULONG i;

    for (i = 0; i < OPENERS; i++) {
        if (table[i] == 0)
            continue;
        want = (BOOL)(one != (GLcontext)0 && slot_ctx[i] == one);
        if (want == direct[i])
            continue;
        CopyMem((APTR)(want ? &MiniGLDispatchTable : &s_wrapped), (APTR)table[i],
                sizeof(MGLDispatchTable));
        table[i]->currentContext = &slot_ctx[i];
        direct[i] = want;
    }
}

/* Under the lock: two or more contexts from now on, every table wrapped. */
static void GoMulti(void)
{
    Forbid();
    s_multi = TRUE;
    Retable();
    Permit();
}

/* Under the lock: back to the direct table if one live context is left (or
 * none), and the backend's state made that context's. */
static void SingleIfOne(void)
{
    GLcontext one;

    s_single_due = FALSE;
    if (!s_multi || s_ncontexts > 1)
        return;
    /* The backend's state first, while every table is still wrapped (nobody
     * is in the backend but this task), and only then the direct table. */
    one = OneLive();
    if (one != (GLcontext)0 && s_running != one) {
        mglv3d_ContextSwitch(s_running, one);
        s_running = one;
    }
    Forbid();
    s_multi = FALSE;
    mini_CurrentContext = one;
    Retable();
    Permit();
}

/* Under the lock: make c the running context, switching the backend's
 * per-context state when another context ran last. FALSE when c is no live
 * context: then nothing is switched. */
static BOOL MakeRunning(GLcontext c)
{
    if (!IsLive(c))
        return FALSE;
    if (c != s_running) {
        mglv3d_ContextSwitch(s_running, c);
        s_running = c;
    }
    mini_CurrentContext = c;
    return TRUE;
}

static void EnterLock(void)
{
    struct Task *me = FindTask(NULL);

    if (s_wait_task != 0 && me == s_wait_task)
        s_wait_task = 0;                 /* BeforeMake: that task is out of its direct call */
    ObtainSemaphore(&ctx_lock);
    if (s_single_due)
        SingleIfOne();
    if (s_retable_due) {
        s_retable_due = FALSE;
        Forbid();
        Retable();
        Permit();
    }
}

/* The wrappers' entry for a slot with a context argument: TRUE when the call
 * is to be made. */
int Sh_Enter(GLcontext c)
{
    EnterLock();
    if (!MakeRunning(c))
        return FALSE;
    CacheNote(FindTask(NULL), c);
    return TRUE;
}

/* The same for the few slots that accept NULL for a context (glGetString,
 * mglTexMemStat): NULL is called through, a stale pointer is not. */
int Sh_EnterNullOk(GLcontext c)
{
    EnterLock();
    if (c == (GLcontext)0)
        return TRUE;
    if (!MakeRunning(c))
        return FALSE;
    CacheNote(FindTask(NULL), c);
    return TRUE;
}

/* The calling task's context for slots without a context argument: its own
 * table's slot, or for a task without one the context of its last call. */
static GLcontext TaskContext(void)
{
    struct Task *me = FindTask(NULL);
    GLcontext c = (GLcontext)0;
    ULONG i;
    int n;

    Forbid();
    i = TaskSlot(me);
    if (i < OPENERS && table[i] != 0)
        c = slot_ctx[i];
    if (c == (GLcontext)0)
        for (n = 0; n < TASKCACHE; n++)
            if (cache_task[n] == me)
                c = cache_ctx[n];
    Permit();
    return c;
}

/* The wrappers' entry for a slot without a context argument (GLU, GLUT,
 * mglChoose*): TRUE when the calling task's context is live and running --
 * the slots that draw or change a context are skipped otherwise. */
int Sh_EnterTask(void)
{
    EnterLock();
    return MakeRunning(TaskContext());
}

/* The wrappers' entry for GLUT's state setters (glutInit, the callback and
 * window-size setters ...): GLUT's state is the library's, so while a GLUT
 * context lives only its own program may change it. */
int Sh_EnterGlut(void)
{
    GLcontext c;

    EnterLock();
    if (s_glut_ctx == (GLcontext)0)
        return TRUE;
    c = TaskContext();
    return (BOOL)(c == s_glut_ctx);
}

/* For the slots called outside the lock that take a context (MGLMainLoop,
 * MGLUnlockDisplay): is it a live one? */
int Sh_IsLive(GLcontext c)
{
    BOOL live;

    Forbid();
    live = IsLive(c);
    Permit();
    return live;
}

/* For mglExit, which only ends a context's main loop: any recorded context,
 * live or forgotten (a loop on a forgotten context can still be ended). */
int Sh_EnterRecorded(GLcontext c)
{
    EnterLock();
    return (BOOL)(RecFind(c) >= 0);
}

void Sh_Leave(void)
{
    ReleaseSemaphore(&ctx_lock);
}

/* mglv3d_LoopGuard: the lock around MGLMainLoop's own flushes; entering
 * answers whether the context is still live (the flush is skipped if not). */
static int Sh_LoopGuard(GLcontext context, int enter)
{
    if (enter)
        return Sh_Enter(context);
    Sh_Leave();
    return 0;
}

/* The makers' and the delete's lock: five seconds at most, then refuse. A
 * plain task (Delay needs a process) waits as any wrapper does. */
static BOOL LockBounded(void)
{
    struct Task *me = FindTask(NULL);
    int n;

    if (me->tc_Node.ln_Type != NT_PROCESS) {
        ObtainSemaphore(&ctx_lock);
        return TRUE;
    }
    for (n = 0; n < 250; n++) {
        if (AttemptSemaphore(&ctx_lock))
            return TRUE;
        Delay(1);
    }
    dbg_puts("[minigl.library] the library lock is held for good (a program crashed in it?) -- refused");
    dbg_newline();
    return FALSE;
}

/* Under the lock. A full list reuses a forgotten context's entry (it can then
 * no longer be deleted: it leaks, as it would have anyway). */
static BOOL Record(GLcontext c, struct Task *me)
{
    int k = RecFind((GLcontext)0), j;

    if (k < 0)
        for (j = 0; j < CONTEXTS && k < 0; j++)
            if (!rec_live[j])
                k = j;
    if (k < 0)
        return FALSE;
    Forbid();
    rec_ctx[k] = c;
    rec_owner[k] = me;
    rec_live[k] = TRUE;
    s_ncontexts++;
    if (s_ncontexts == 1 && !s_multi)
        mini_CurrentContext = c;         /* the one context: GLU and GLUT read it */
    Permit();
    return TRUE;
}

/* Under Forbid: no slot, no cache entry and no shared pointer keeps c. */
static void Drop(GLcontext c)
{
    ULONG i;
    int n;

    if (mini_CurrentContext == c)
        mini_CurrentContext = (GLcontext)0;
    if (s_glut_ctx == c)
        s_glut_ctx = (GLcontext)0;
    for (i = 0; i < OPENERS; i++)
        if (slot_ctx[i] == c)
            slot_ctx[i] = (GLcontext)0;
    for (n = 0; n < TASKCACHE; n++)
        if (cache_ctx[n] == c) {
            cache_task[n] = 0;
            cache_ctx[n] = (GLcontext)0;
        }
}

/* Under the lock, after the backend deleted rec_ctx[k]: gone for good. */
static void Unrecord(int k)
{
    GLcontext c = rec_ctx[k];

    Forbid();
    if (s_running == c)
        s_running = (GLcontext)0;        /* its state went with it */
    Drop(c);
    if (rec_live[k] && s_ncontexts > 0)
        s_ncontexts--;
    rec_ctx[k] = (GLcontext)0;
    rec_owner[k] = 0;
    rec_live[k] = FALSE;
    Retable();
    Permit();
}

/* Under Forbid (LibClose): rec_ctx[k]'s task has gone. Not live any more, so
 * no call runs on it; the other tables' slots that hold it keep it (they go
 * wrapped at the caller's Retable), so its program's own mglDeleteContext --
 * from another task -- can still free it. The backend's state is left alone (if
 * it was running, the next switch saves it into the context, which stays
 * allocated). */
static void Forget(int k)
{
    GLcontext c = rec_ctx[k];
    int n;

    if (!rec_live[k])
        return;
    rec_live[k] = FALSE;
    if (s_ncontexts > 0)
        s_ncontexts--;
    if (mini_CurrentContext == c)
        mini_CurrentContext = (GLcontext)0;
    if (s_glut_ctx == c)
        s_glut_ctx = (GLcontext)0;
    for (n = 0; n < TASKCACHE; n++)
        if (cache_ctx[n] == c) {
            cache_task[n] = 0;
            cache_ctx[n] = (GLcontext)0;
        }
}

/* Under the lock, before a context is made. A SECOND live context switches
 * every table to the wrapped form; the task of the first one may be in the
 * middle of a direct call, so the maker waits until that task has come
 * through a wrapper (it blocks there on the lock this task holds), half a
 * second at most. Then the running context's state is saved and the
 * backend's globals left empty for the new one: the backend's create works
 * on them. */
static void BeforeMake(struct Task *me)
{
    int k, n;

    if (s_ncontexts > 0 && !s_multi) {
        k = RecFind(OneLive());
        GoMulti();
        if (k >= 0 && rec_owner[k] != me && me->tc_Node.ln_Type == NT_PROCESS) {
            s_wait_task = rec_owner[k];
            for (n = 0; n < 25 && s_wait_task != 0; n++)
                Delay(1);
            s_wait_task = 0;
        }
    }
    if (s_running != (GLcontext)0) {
        mglv3d_ContextSwitch(s_running, (GLcontext)0);
        s_running = (GLcontext)0;
    }
}

/* Under the lock, after a create: the new context is the running one (the
 * backend's globals hold its fresh state) and its maker's table holds it. */
static void AfterMake(GLcontext c, struct Task *me)
{
    ULONG i;

    if (s_running == (GLcontext)0)
        s_running = c;
    Forbid();
    i = TaskSlot(me);
    if (i < OPENERS && table[i] != 0)
        slot_ctx[i] = c;
    s_retable_due = TRUE;                /* the inline stores it in its program's table */
    Retable();
    Permit();
}

extern void *MGLCreateContext(int offx, int offy, int w, int h);
extern void *MGLCreateContextFromID(GLint ID, GLint *w, GLint *h);
extern void *MGLCreateContextFromWindow(struct Window *window);
extern void *MGLCreateContextFromBitMap(struct BitMap *bitmap);
extern void MGLDeleteContext(GLcontext context);
extern int GLUTCreateWindow(const char *title);
extern int GLUTEnterGameMode(void);
extern void GLUTLeaveGameMode(void);
extern void GLUTMainLoop(void);

/* The makers: a new context is recorded as the caller's. A full record list,
 * a live GLUT context or a lock held for good refuses the create (NULL). */
#define MAKE(call)                                        \
    struct Task *me = FindTask(NULL);                     \
    void *c = 0;                                          \
    if (!LockBounded())                                   \
        return 0;                                         \
    if (s_glut_ctx == (GLcontext)0) {                     \
        BeforeMake(me);                                   \
        c = call;                                         \
        if (c && Record((GLcontext)c, me))                \
            AfterMake((GLcontext)c, me);                  \
        else if (c) {                                     \
            MGLDeleteContext((GLcontext)c);               \
            c = 0;                                        \
        }                                                 \
        SingleIfOne();                                    \
    }                                                     \
    ReleaseSemaphore(&ctx_lock);                          \
    return c

void *Shell_MGLCreateContext(int offx, int offy, int w, int h)
{
    MAKE(MGLCreateContext(offx, offy, w, h));
}

void *Shell_MGLCreateContextFromID(GLint ID, GLint *w, GLint *h)
{
    MAKE(MGLCreateContextFromID(ID, w, h));
}

void *Shell_MGLCreateContextFromWindow(struct Window *window)
{
    MAKE(MGLCreateContextFromWindow(window));
}

void *Shell_MGLCreateContextFromBitMap(struct BitMap *bitmap)
{
    MAKE(MGLCreateContextFromBitMap(bitmap));
}

/* A recorded context, live or forgotten, is deleted as the running one; any
 * other pointer is no context and is left alone. */
void Shell_MGLDeleteContext(GLcontext context)
{
    int k;

    if (context == (GLcontext)0 || !LockBounded())
        return;
    k = RecFind(context);
    if (k >= 0 && !rec_live[k] && s_glut_ctx != (GLcontext)0)
        k = -1;                          /* GLUT's teardown runs outside the lock: leave it be (it leaks) */
    if (k >= 0) {
        /* A forgotten context while one live context runs DIRECT: wrap first
         * (and wait for that program to leave its direct call), so the switch
         * below does not change the state under it. */
        if (!rec_live[k] && s_ncontexts > 0 && !s_multi)
            BeforeMake(FindTask(NULL));
        if (context != s_running) {
            mglv3d_ContextSwitch(s_running, context);
            s_running = context;
        }
        mini_CurrentContext = context;
        MGLDeleteContext(context);
        Unrecord(k);
        SingleIfOne();
    }
    ReleaseSemaphore(&ctx_lock);
}

/* GLUT makes its context inside the backend and keeps it in the backend's
 * mini_CurrentContext; its inline does not store it in the table, so the
 * shell does. Only with no other context alive (see above). */
static int GlutMade(int r, GLcontext before, struct Task *me)
{
    GLcontext c = mini_CurrentContext;

    if (r && c != (GLcontext)0 && c != before && Record(c, me)) {
        s_glut_ctx = c;
        AfterMake(c, me);
    }
    return r;
}

int Shell_GLUTCreateWindow(const char *title)
{
    struct Task *me = FindTask(NULL);
    GLcontext before;
    int r = 0;

    if (!LockBounded())
        return 0;
    before = mini_CurrentContext;
    if (s_ncontexts == 0) {
        BeforeMake(me);
        r = GlutMade(GLUTCreateWindow(title), before, me);
    }
    ReleaseSemaphore(&ctx_lock);
    return r;
}

int Shell_GLUTEnterGameMode(void)
{
    struct Task *me = FindTask(NULL);
    GLcontext before;
    int r = 0;

    if (!LockBounded())
        return 0;
    before = mini_CurrentContext;
    if (s_ncontexts == 0) {
        BeforeMake(me);
        r = GlutMade(GLUTEnterGameMode(), before, me);
    }
    ReleaseSemaphore(&ctx_lock);
    return r;
}

/* After a GLUT call that may have deleted the GLUT context inside the backend
 * (its teardown deletes it and clears mini_CurrentContext). The GLUT context
 * is the only one alive, so the shared pointer is reliable here. */
static void GlutGoneIfCleared(void)
{
    int k;

    ObtainSemaphore(&ctx_lock);
    if (s_glut_ctx != (GLcontext)0 && mini_CurrentContext != s_glut_ctx) {
        k = RecFind(s_glut_ctx);
        if (k >= 0)
            Unrecord(k);
        s_glut_ctx = (GLcontext)0;
    }
    ReleaseSemaphore(&ctx_lock);
}

void Shell_GLUTLeaveGameMode(void)
{
    GLUTLeaveGameMode();
    GlutGoneIfCleared();
}

/* Not under the lock: the main loop is the whole program, and it runs alone.
 * Only the GLUT context's own program runs it: GLUT's state is the library's,
 * so a second GLUT program -- its glutInit skipped, its window refused --
 * would otherwise pass GLUT's "is there a window" test on the first one's
 * state and run the first program's loop in its own task. */
void Shell_GLUTMainLoop(void)
{
    BOOL mine;

    Forbid();
    mine = (BOOL)(s_glut_ctx != (GLcontext)0 && TaskContext() == s_glut_ctx);
    Permit();
    if (!mine)
        return;
    GLUTMainLoop();
    GlutGoneIfCleared();
}

/* LibClose, under Forbid: the task's last close. Its contexts are forgotten
 * and its table goes back to the wrapped form with an empty slot (stray calls
 * through it are then skipped); the table itself is kept for the next opener
 * and freed at expunge. The backend's state is not touched here, so the
 * switch back to the direct table is left to the next locked call. */
static void ForgetTask(struct Task *me, ULONG i)
{
    int k, n;

    for (k = 0; k < CONTEXTS; k++)
        if (rec_ctx[k] != (GLcontext)0 && rec_owner[k] == me)
            Forget(k);
    for (n = 0; n < TASKCACHE; n++)
        if (cache_task[n] == me) {
            cache_task[n] = 0;
            cache_ctx[n] = (GLcontext)0;
        }
    if (i < OPENERS && table[i] != 0)
        slot_ctx[i] = (GLcontext)0;
    Retable();                           /* no table stays direct on a forgotten context */
    if (s_multi && s_ncontexts <= 1)
        s_single_due = TRUE;
}

/* The calling task's own table, wrapped with an empty slot until a create
 * puts a context in it; NULL for a task beyond OPENERS or without memory for
 * one (MiniGLOpen then fails cleanly). */
static const MGLDispatchTable *LibGetDispatchTable(void)
{
    struct Task *me = FindTask(NULL);
    MGLDispatchTable *t = 0;
    ULONG i;

    Forbid();
    i = TaskSlot(me);
    if (i < OPENERS) {
        t = table[i];
        if (t == 0) {
            t = (MGLDispatchTable *)AllocVec(sizeof(MGLDispatchTable), MEMF_ANY);
            if (t != 0) {
                CopyMem((APTR)&s_wrapped, (APTR)t, sizeof(MGLDispatchTable));
                slot_ctx[i] = (GLcontext)0;
                t->currentContext = &slot_ctx[i];
                direct[i] = FALSE;
                table[i] = t;
            }
        }
    }
    Permit();
    return t;
}
#else
/*
 * WHOSE THE ONE CONTEXT IS (the classic build). The library has one current
 * context for every client: the dispatch table's currentContext points at the
 * backend's global mini_CurrentContext, and LibClose clears it only when
 * nobody has the library open any more.
 */
static GLcontext ctx_made = (GLcontext)0;
static struct Task *ctx_owner = 0;

#define OPENERS 32
static struct Task *opener[OPENERS];
static UWORD opens[OPENERS];

static const MGLDispatchTable *LibGetDispatchTable(void)
{
    return &MiniGLDispatchTable;
}
#endif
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
    InitSemaphore(&ctx_lock);
    /* LibOpen runs MGLInit once and LibExpunge MGLTerm: nothing inside the
     * backend may terminate for the library (GLUT's teardown, glut.c). */
    {
        extern GLboolean mglv3d_SharedLibrary;

        mglv3d_SharedLibrary = GL_TRUE;
    }
    /* The wrapped table; the makers, the delete and GLUT's window and
     * game-mode makers are the shell's own (MiniGLDispatchTable's), which
     * lock for themselves. The direct form is MiniGLDispatchTable itself. */
    CopyMem((APTR)&MiniGLDispatchTable, (APTR)&s_wrapped, sizeof(MGLDispatchTable));
    Sh_FillWrapped(&s_wrapped);
    s_wrapped.MGLCreateContext           = MiniGLDispatchTable.MGLCreateContext;
    s_wrapped.MGLCreateContextFromID     = MiniGLDispatchTable.MGLCreateContextFromID;
    s_wrapped.MGLCreateContextFromWindow = MiniGLDispatchTable.MGLCreateContextFromWindow;
    s_wrapped.MGLCreateContextFromBitMap = MiniGLDispatchTable.MGLCreateContextFromBitMap;
    s_wrapped.MGLDeleteContext           = MiniGLDispatchTable.MGLDeleteContext;
    s_wrapped.GLUTCreateWindow           = MiniGLDispatchTable.GLUTCreateWindow;
    s_wrapped.GLUTEnterGameMode          = MiniGLDispatchTable.GLUTEnterGameMode;
    mglv3d_LoopGuard = Sh_LoopGuard;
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

#ifdef PISTORM3D
    dbg_puts("[minigl.library] context mode: a table per task, wrapped unless it holds the one context");
#else
    dbg_puts("[minigl.library] context mode: global-direct");
#endif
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
#ifdef PISTORM3D
            if (opener[i] != me) {       /* a new task here (maybe at a dead one's address) */
                int n;

                for (n = 0; n < TASKCACHE; n++)
                    if (cache_task[n] == me) {
                        cache_task[n] = 0;
                        cache_ctx[n] = (GLcontext)0;
                    }
            }
#endif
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

#ifdef PISTORM3D
    /* The task's last close forgets its contexts and empties its table (see
     * "SEVERAL PROGRAMS AT ONCE"); any other close, a library probe's
     * included, leaves the running programs alone. With nobody left nothing
     * is live any more. */
    if (last)
        ForgetTask(me, i);
    if (base->lib.lib_OpenCnt == 0) {
        int k;

        for (k = 0; k < CONTEXTS; k++)
            if (rec_ctx[k] != (GLcontext)0)
                Forget(k);
        mini_CurrentContext = (GLcontext)0;
        s_multi = FALSE;
        s_single_due = FALSE;
        Retable();
    }
#else
    /* Single-current-context library: do not retain a stale backend
     * context once nobody has the library open. */
    if ((last && ctx_owner == me) || base->lib.lib_OpenCnt == 0) {
        mini_CurrentContext = (GLcontext)0;
        ctx_made = (GLcontext)0;
        ctx_owner = 0;
    }
#endif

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

#ifdef PISTORM3D
    {
        ULONG i;

        for (i = 0; i < OPENERS; i++)
            if (table[i] != 0) {
                FreeVec(table[i]);
                table[i] = 0;
            }
    }
#endif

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
