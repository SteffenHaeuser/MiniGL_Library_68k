/*
 * $Id: context.c,v 1.1.1.1 2000/04/07 19:44:51 hfrieden Exp $
 *
 * $Date: 2000/04/07 19:44:51 $
 * $Revision: 1.1.1.1 $
 *
 * (C) 1999 by Hyperion
 * All rights reserved
 *
 * This file is part of the MiniGL library project
 * See the file Licence.txt for more details
 *
 */

/*
 * Modified by Dennis van der Boon for use on the PiStorm with Pi4.
 * Copyright 2025-2026.
 */

/*
 * MiniGLV3D fork of MiniGL/src/context.c, the context-lifecycle layer.
 *
 * Almost every function in the original either opened a Warp3D
 * context/screen/window directly or touched W3D_Context internals
 * (CPFlags/VPFlags/TPFlags, the Vertex Array Pipeline fast-path fields)
 * that have no V3D equivalent. The decisions below are referenced by name
 * from the functions that depend on them:
 *
 * DISPLAY OPENING -- the original had two independent, Warp3D-coupled
 * paths: vid_OpenDisplay (fullscreen, custom screen + AllocScreenBuffer-
 * based double buffering, flipped via ChangeScreenBuffer) and
 * vid_OpenWindow (windowed, AllocBitMap + ClipBlit each frame). This
 * backend has no "swap buffers" primitive: V3D renders directly into the
 * memory of a locked bitmap, at the address and stride LockBitMapTags
 * returns (context->vmembase/bprow).
 *   - vid_OpenDisplay (fullscreen): opens a custom screen in a
 *     PIXFMT_BGRA32 mode of the requested size. Single-buffer mode (the
 *     default) renders into the screen's own bitmap
 *     (screen->RastPort.BitMap). It also opens a borderless backdrop
 *     window on that screen purely for Intuition input (IDCMP) -- the
 *     original did this too (its own vid_OpenDisplay opens a
 *     WFLG_BACKDROP|WFLG_BORDERLESS window even in "fullscreen" mode):
 *     MGLMainLoop (others.c) reads key/mouse events from that window's
 *     UserPort, so without it MGLMainLoop cannot run in fullscreen. The
 *     window is context->inputWindow, separate from context->v3dWindow,
 *     which stays NULL in fullscreen. A LockBitMapTags lock held on the
 *     screen's bitmap for the whole session hangs once that window opens
 *     -- cybergraphics.library forbids library calls while a bitmap is
 *     locked, and documents the address as valid only inside the lock --
 *     so the lock lives on the submit task and spans one render (see
 *     MGLSubmitter).
 *   - vid_OpenWindow (windowed): opens a window on the default public
 *     screen (LockPubScreen(NULL)), as the original did, and an AllocBitMap
 *     for the drawable area -- 32-bit, unlike the original's 8-bit
 *     offscreen bitmap: V3D writes RGBA8 with no format-conversion step,
 *     so the offscreen target must already be the format V3D writes.
 *     LockBitMapTags on that bitmap gives the same direct-address/stride
 *     access as fullscreen mode. MGLSwitchDisplay copies it into the
 *     window with the original's ClipBlit call (AmigaOS/CGX API, no Warp3D
 *     coupling).
 *   - MGLSwitchDisplay: fullscreen single-buffer mode (the default) has
 *     nothing to do after the present (it already draws directly into the
 *     visible screen bitmap); windowed mode keeps the original's ClipBlit
 *     call.
 *   - Buffers[3]/NumBuffers/BufNr: the buffer count is chosen at runtime
 *     with mglChooseNumberOfBuffers and honoured in fullscreen:
 *     1 (the default) = single buffer, no vsync. 2 or 3 = fullscreen
 *     double buffering: two AllocScreenBuffer buffers, render into the
 *     back one, wait for the render, then one ChangeScreenBuffer. That
 *     call is ASYNCHRONOUS -- it asks Intuition to install the buffer and
 *     reports completion through dbi_SafeMessage -- so the message is
 *     collected at the START of the next frame, with that frame's CPU work
 *     in between. The rate still follows the refresh, because a buffer
 *     cannot be drawn into while it is displayed, and a frame never tears.
 *     A request of 3 gets 3, and that is the configuration the asynchronous
 *     flip pays in: the frame renders into a buffer displaced a whole flip
 *     ago and waits for no message at all.
 *     mglEnableSync applies to SINGLE buffering only -- with two or more the
 *     flip already waits for a blank, and syncing again would halve the
 *     rate. See vid_OpenDisplay's and MGLSwitchDisplay's own comments.
 *   - MGLResizeContext: the original had a separate ~170-line
 *     vid_ReopenDisplay that duplicated most of vid_OpenDisplay just to
 *     resize a live screen while preserving the Warp3D context. Here it is
 *     close-then-reopen at the new size, which tears down and rebuilds
 *     both the Amiga screen/window and the backend's V3DContext, whose GPU
 *     memory pools are sized at create/resize time (v3d_context.h).
 *
 * GLClear -- the original's GLClear was Warp3D immediate-mode: lock
 * hardware, W3D_ClearDrawRegion/W3D_ClearZBuffer touch memory directly,
 * unlock. There is no such immediate "clear now" primitive in this
 * tile-based architecture -- clearing is declared as part of a
 * binning+render frame submission (TileRenderingModeCFGClearColorsPart1 /
 * ClearTileBuffers / TileRenderingModeCFGZSClearValues). A full-drawable
 * GLClear records what to clear and gl_FramePresent emits it; see GLClear's
 * own comments.
 *
 * MGLSetState -- the original immediately toggled W3D_SetState booleans
 * (alpha test, blend, texture mapping, fog, depth test, dither, point
 * smooth, perspective). Every W3D_SetState call is dropped; each case
 * updates its GLcontext-level field (AlphaTest_State, Blend_State,
 * Texture2D_State[], CullFace_State, etc.), which others.c's
 * GLGetBooleanv/GLIsEnabled read back and which draw.c reads when it sets
 * up each draw (e.g. Blend_State for the blend enable, Texture2D_State[]
 * for the textured shader variant). Alpha testing, for one, is a SHADER
 * VARIANT choice on V3D (dedicated alpha-test fragment shaders), not a
 * state bit. Two cases also mirror directly into V3DContext fields:
 * GL_ALPHA_TEST -> backend.alpha_test_enable, GL_SCISSOR_TEST ->
 * backend.scissor_enable (fog's equivalent field, backend.fog_enable, is
 * deliberately NOT mirrored here -- fog_Set's sync (fog.c, inlined in
 * draw.c) owns that field, and a second writer would serve no purpose).
 * MGL_PERSPECTIVE_MAPPING had no stored state at all even in the original
 * (pure immediate W3D_SetState, nothing to query back) -- a no-op here,
 * kept as an explicit empty case.
 *
 * GLScissor -- the original wrote to TWO different destinations depending
 * on whether scissor testing was CURRENTLY enabled: an immediate
 * W3D_SetScissor call when enabled, or a stashed "restore-to-this-when-
 * disabled" rect when disabled (MGLSetState's GL_SCISSOR_TEST case restored
 * that stash on disable). Here draw.c's per-draw ClipWindow packet reads
 * backend.scissor_x/y/w/h *and* backend.scissor_enable together -- with
 * scissor_enable off it uses the viewport rectangle alone -- so GLScissor
 * writes backend.scissor_x/y/w/h regardless of the current enable state. The Y-flip uses `context->backend.height` (the
 * render-target height V3D was sized to, via v3d_context_init) instead of
 * the original's `context->w3dWindow->Height`, so GLScissor is correct in
 * every display mode and does not depend on a window existing at all.
 *
 * MGLInitContext -- the original's Warp3D-typed initialisation is replaced
 * as follows:
 *  (1) w3dTexBuffer/w3dTexMemory allocation -> textureObjects allocation
 *      (context.h's rename; w3dTexMemory has no analog, dropped).
 *  (2) context->w3dFog.fog_start/end/density/fog_color.r/g/b (W3D_Fog-typed)
 *      -> context->backend.fog_start/end/density/fog_r/g/b (matches fog.c's
 *      own field mapping).
 *  (3) The "Vertex Array Pipeline" block (context->w3dContext->CPFlags/
 *      VPFlags/TPFlags/TPVOffs, context->ArrayPointer.colormode/vertexmode
 *      using W3D_COLOR_FLOAT/W3D_CMODE_RGBA/W3D_VERTEX_F_F_D) configured
 *      Warp3D's OWN vertex-array hardware acceleration fast path -- V3D's
 *      native equivalent is the attribute-record assembly
 *      (VertexArrayPrims/glShaderStateAttributeRecord), architecturally
 *      different. The CPFlags/VPFlags/TPFlags/TPVOffs lines (literal
 *      W3D_Context field writes) are dropped entirely -- no such struct
 *      exists here. The plain pointer/stride fields
 *      (ArrayPointer.colors/texcoords/verts) ARE ported, using the
 *      corrected MGLVertex_t field paths: `.color` (top-level field, not
 *      `.v.color`) and `.v.u0`/`.v.v0` (not `.v.u`/`.v.v`).
 *
 * GLDepthFunc -- GL_NEVER..GL_ALWAYS map onto the V3D_Z_* IDs
 * (backend/include/v3d_context.h), stored in backend.zmode; see that
 * enum's own comment for how the draw path consumes it.
 *
 * GLDepthMask/GLClearColor/GLClearDepth -- pure state, stored in
 * GLcontext_t fields; the original's W3D_SetState call (GLDepthMask) and
 * W3D_Double cast (GLClearDepth) are dropped.
 *
 * MGLLockDisplay/MGLUnlockDisplay/MGLLockBack/MGLLockMode -- Warp3D's
 * "lock hardware, get a direct framebuffer pointer, unlock" model doesn't
 * exist in this backend (the only hardware-touching primitive is submitting
 * a whole binning/render CL -- see GLClear above). These are state-only
 * stubs with no hardware call; MGLLockDisplay/MGLUnlockDisplay/MGLLockBack
 * still track context->v3dLocked. MGLLockBack's MGLLockInfo
 * (width/height/pixel_format/base_address/pitch) is filled from
 * context->backend.width/height and context->vmembase/bprow instead of
 * W3D_Context's fields -- format is always RGBA8 (V3D has one fixed
 * format, no negotiation, matching context.h's own w3dFormat-dropped
 * rationale).
 *
 * mglGetSupportedScreenModes / MGLCreateContextFromID -- in the original,
 * mglGetSupportedScreenModes is built on Warp3D's own screen-mode
 * enumeration API (W3D_GetScreenmodeList / W3D_ScreenMode), which has no
 * V3D equivalent (V3D isn't a Warp3D driver, it doesn't register mode
 * lists with one), and MGLCreateContextFromID opens a Warp3D context on a
 * mode ID from that list. Both are stubs here rather than an AmigaOS-native mode-enumeration
 * replacement. MGLCreateContext (the explicit-w/h constructor) is fully
 * ported.
 */

#include "sysinc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../backend/include/v3d_device.h"
#include "../../backend/include/v3d_context.h"
#include "../../backend/include/v3d_commands.h"
#include "../../backend/include/v3d_clbuf.h"
#include "../../backend/hw/v3d_hw.h"
#include "../../backend/hw/v3d_regs.h"
#include "../../backend/hw/v3d_submit_timeout.h"
/*
 * gl_FramePresent and MGLFlushPendingRender wait for the GPU only through
 * the bounded-timeout functions (v3d_wait_binning_timeout/
 * v3d_wait_render_timeout, backend/hw/v3d_submit_timeout.c): an unbounded
 * wait genuinely, if rarely, never completes on real hardware (not a logic
 * bug -- an actual GPU-completion-signal miss), and with no timeout that's
 * an unrecoverable hard hang.
 *
 * PER-FRAME LOCKING: vid_OpenDisplay never locks at open time;
 * gl_FramePresent locks fresh immediately before each render, and
 * MGLFlushPendingRender releases the lock after waiting for that render
 * (see vid_OpenDisplay's own comment for the cybergraphics.library rule
 * behind this).
 *
 * DOUBLE BUFFERING uses the same per-frame lock: gl_FramePresent locks the
 * current back buffer (context->Buffers[context->BufNr]->sb_BitMap)
 * instead of the screen bitmap. Without a real lock held during the GPU
 * render into a buffer, the display shows a stuck or repeated buffer, and a
 * lock held across the flip shows nothing at all. So the lock is held for
 * the render only and released before ChangeScreenBuffer.
 */
#include "../../backend/hw/v3d_debug.h"

#ifdef MGLV3D_FRAMEPROF
#include <proto/timer.h>       /* ReadEClock -- resolves through TimerBase */
/*
 * WHERE THE FRAME GOES, with no per-frame timer call.
 *
 * Both GPU waits poll a register in a loop, and each iteration is a real
 * PiStorm-bridge read, so the iteration counters already measure the waits --
 * in units of one bridge read. ONE calibration at init converts that to
 * microseconds; the per-frame cost is an add, so a build with this on stays
 * fps-comparable. ReadEClock costs ~26 us a call and is not affordable per
 * frame, which is what this arrangement avoids.
 *
 * Calls are counted separately from iterations because the submitter's tick
 * usually polls the render done and releases BEFORE the application reaches
 * MGLFlushPendingRender -- a frame that never waited must not be averaged in
 * as a short wait.
 *
 * The block's own frame time comes from ONE ReadEClock per block, so every run
 * reports its own fps and a wait in microseconds can be turned into a share of
 * the frame without asking the application for anything. At a block of 1000
 * that is 26 ns a frame.
 */
extern v3d_u32 g_mglv3d_render_wait_iterations;
extern v3d_u32 g_mglv3d_binning_wait_iterations;

static ULONG  g_fp_rwait_iters, g_fp_rwait_calls;
static ULONG  g_fp_bwait_iters, g_fp_bwait_calls;
static double g_fp_us_per_read;

/* How much work the application actually hands the driver, from draw.c's
 * census -- which the library build normally compiles out, so this build
 * passes -UMGLV3D_NO_FRAME_CENSUS to get it back. Accumulated at the reset
 * site, which runs BEFORE the report. */
static ULONG  g_fp_draws, g_fp_verts, g_fp_maxcount;

/* The timer stays open for the life of the profiler: the block clock needs it,
 * and reopening per block would cost more than the read. Diagnostic build
 * only, so it is released at context teardown and nowhere else. */
static struct MsgPort      *g_fp_port;
static struct timerequest  *g_fp_io;
static struct Device       *g_fp_hadTimerBase;
static ULONG                g_fp_freq;
static struct EClockVal     g_fp_blockStart;
static int                  g_fp_blockStarted;

static double mglv3d_fp_secs_since_block(void)
{
	struct EClockVal now;
	double ticks;

	if (!g_fp_freq || !g_fp_blockStarted)
		return 0.0;

	ReadEClock(&now);
	/* Both halves differenced, each cast BEFORE subtracting -- glut.c's
	 * arithmetic, for the reasons given there. */
	ticks = ((double)now.ev_hi - (double)g_fp_blockStart.ev_hi) * 4294967296.0
	      + ((double)now.ev_lo - (double)g_fp_blockStart.ev_lo);
	g_fp_blockStart = now;
	return ticks / (double)g_fp_freq;
}

static void mglv3d_fp_calibrate(void)
{
	extern struct Device *TimerBase;   /* glut.c's; NULL unless GLUT ran */
	struct EClockVal a, b;
	ULONG i;
	const ULONG N = 20000;

	/* KEYED ON THE TIMER, NOT ON THE CALIBRATION VALUE. These statics are
	 * per-LIBRARY and the library stays resident between games, so a second
	 * game finds the first one's g_fp_us_per_read still set while
	 * mglv3d_fp_close has already shut the timer -- guarding on the value
	 * then skipped the reopen and the block clock read zero all run.
	 * Recalibrated per context on purpose: the per-read cost has come out at
	 * 91 ns and at 123 ns in different sessions, so the previous game's
	 * figure is not this one's. */
	if (g_fp_io)
		return;

	g_fp_port = CreateMsgPort();
	if (!g_fp_port)
		return;
	g_fp_io = (struct timerequest *)CreateIORequest(g_fp_port,
	                                                sizeof(struct timerequest));
	if (!g_fp_io)
	{
		DeleteMsgPort(g_fp_port);
		g_fp_port = NULL;
		return;
	}
	if (OpenDevice((STRPTR)"timer.device", UNIT_MICROHZ,
	               (struct IORequest *)g_fp_io, 0) != 0)
	{
		DeleteIORequest(g_fp_io);
		DeleteMsgPort(g_fp_port);
		g_fp_io = NULL;
		g_fp_port = NULL;
		return;
	}

	g_fp_hadTimerBase = TimerBase;
	if (!TimerBase)
		TimerBase = (struct Device *)g_fp_io->tr_node.io_Device;

	g_fp_freq = ReadEClock(&a);
	for (i = 0; i < N; ++i)
		(void)v3d_get_render_frame_count();
	ReadEClock(&b);

	if (g_fp_freq != 0)
	{
		/* Both halves differenced, each cast BEFORE subtracting -- glut.c's
		 * arithmetic, for the same reasons given there. */
		double ticks = ((double)b.ev_hi - (double)a.ev_hi) * 4294967296.0
		             + ((double)b.ev_lo - (double)a.ev_lo);
		g_fp_us_per_read = 1000000.0 * ticks / (double)g_fp_freq / (double)N;
		E(("FPROF calibration: %lu register reads, %ld ns each, eclock %lu Hz\n",
		   (ULONG)N, (LONG)(g_fp_us_per_read * 1000.0), g_fp_freq));
	}
	else
	{
		E(("FPROF calibration: NO ECLOCK -- waits in spins only, no frame time\n"));
	}

	/* CachePreDMA costs ~70 us a call, measured over SMALL ranges, so that
	 * figure is the trap and says nothing about the bytes. It decides whether
	 * flush_for_dma's four calls can become one over a merged 20 MB block, so
	 * time the same call at three lengths three orders apart. */
	if (g_fp_freq != 0)
	{
		UBYTE *buf = (UBYTE *)AllocVec(4UL * 1024 * 1024, MEMF_ANY);
		if (buf)
		{
			static const ULONG lens[3] = { 4096UL, 262144UL, 4194304UL };
			ULONG k;

			for (k = 0; k < 3; ++k)
			{
				struct EClockVal c, d;
				ULONG len, rep;
				double ticks;

				ReadEClock(&c);
				for (rep = 0; rep < 8; ++rep)
				{
					len = lens[k];
					CachePreDMA((APTR)buf, (LONG *)&len, 0);
				}
				ReadEClock(&d);
				ticks = ((double)d.ev_hi - (double)c.ev_hi) * 4294967296.0
				      + ((double)d.ev_lo - (double)c.ev_lo);
				E(("FPROF CachePreDMA %7lu bytes = %ld us a call\n", lens[k],
				   (LONG)(1000000.0 * ticks / (double)g_fp_freq / 8.0)));
			}
			FreeVec(buf);
		}
	}

	/* The first block's clock starts after the calibration, not before, so
	 * none of it is charged to the block. */
	ReadEClock(&g_fp_blockStart);
	g_fp_blockStarted = 1;
}

static void mglv3d_fp_close(void)
{
	extern struct Device *TimerBase;

	if (g_fp_io)
	{
		if (!g_fp_hadTimerBase)
			TimerBase = NULL;
		CloseDevice((struct IORequest *)g_fp_io);
		DeleteIORequest(g_fp_io);
		g_fp_io = NULL;
	}
	if (g_fp_port)
	{
		DeleteMsgPort(g_fp_port);
		g_fp_port = NULL;
	}
	g_fp_blockStarted = 0;
	g_fp_freq = 0;
}
#endif

/* The frame submission task: timer.device for the tick that releases the
 * bitmap lock when the application goes quiet, and alib's NewList for the
 * two message ports. */
#include <devices/timer.h>
#include <inline/alib.h>



extern void GLMatrixInit(GLcontext context);
GLboolean MGLInitContext(GLcontext context);

extern struct IntuitionBase *IntuitionBase;
extern struct ExecBase *SysBase;
extern struct GfxBase *GfxBase;
extern struct DosLibrary *DOSBase;
extern struct Library *CyberGfxBase;

GLcontext mini_CurrentContext;

extern void tex_FreeTextures(GLcontext context);

#ifndef NLOGGING
int MGLDebugLevel;
#endif

/* Default values for new context */

/* Surgeon: bumped vertexBufferSize from 40 because of increased
 * requirement for clipping space due to buffering (MiniGL source).
 *
 * 1024 is where it stops paying: chunk_cap is min(VertexBufferSize,
 * MGL_MAXVERTS), so a larger value cannot widen a gather, and every
 * game sets its own anyway. What it still buys above that is display
 * list capacity, where overflow is silent. */

/* 4096, not the original's 2048: Quake2's own texture numbers run past
 * 2048. A name at or above this size is refused (tex_NameInRange,
 * texture.c) rather than used as an index into
 * context->textureObjects[]/GeneratedTextures[], so this size is headroom,
 * not a safety margin. Each entry costs sizeof(V3DTexture*) +
 * sizeof(GLubyte).
 *
 * The ceiling is enforced in mglChooseTextureBufferSize and again at the
 * allocation. File-local because both of those are in this file, so it needs
 * no client header. 1M names cost ~5 MB, and keeping the count below 2^30 is
 * what stops sizeof(V3DTexture *) * count wrapping to a few bytes while
 * textureObjectCount stays huge -- every name would then pass the range test
 * and index an allocation that is not there. */
#define MGL_DEF_TEXTURE_NAMES 4096
#define MGL_MAX_TEXTURE_NAMES 1048576

/* numberOfBuffers: read by vid_OpenDisplay only -- 1 = single buffer
 * without vsync, 2 or 3 = fullscreen double buffering with vsync (see this
 * file's header comment). Windowed mode always renders single-buffer.
 *
 * A request of 2 or more is honoured in fullscreen, and caps the frame rate at
 * the display's refresh: ChangeScreenBuffer waits for a blank inside the call.
 * It waits for ONE, so a frame whose own work exceeds a refresh period takes
 * two of them and the rate halves. mglEnableSync is refused in this mode for
 * the same reason -- see MGLEnableSync.
 *
 * pixelDepth is accepted-but-vestigial API -- V3D always renders 32-bit
 * RGBA8, so the setter is kept only so mglChoosePixelDepth callers still
 * link and don't error. vid_OpenDisplay does not pass it as SA_Depth:
 * CyberGraphX's CYBRIDATTR_DEPTH only counts RGB, not alpha, so the
 * PIXFMT_BGRA32 mode vid_OpenDisplay searches for (32-bit storage:
 * 8+8+8 color + 8 alpha) reports its own depth as 24, not 32, and
 * requesting SA_Depth=32 against that mode can make OpenScreenTags fail
 * with errorCode=7 (OSERR_TOODEEP). SA_Depth is the mode's real depth. */
/*
 * THE PENDING REQUESTS. Every mglChoose and mglProhibit setter writes here,
 * and they all run BEFORE a context exists -- which is why these cannot live
 * in GLcontext and have to be file statics. One struct so there is one thing
 * to reset and, more to the point, ONE copy of the defaults.
 *
 * This does not make the library reentrant and is not meant to. gl.h expands
 * every gl* macro to GLFoo(mini_CurrentContext, ...), 188 times, so the single
 * current-context global is what makes this driver single-context, and it is
 * compiled into every client that exists.
 */
typedef struct
{
	int       vertexBufferSize;   /* entries in the vertex buffer */
	int       mtBufferSize;       /* verts of multitexture storage */
	int       textureBufferSize;  /* texture names */
	GLboolean windowMode;         /* GL_TRUE a window, GL_FALSE a screen */
	GLboolean closeWorkbench;     /* mglProposeCloseDesktop's request */
	GLboolean noMipMapping;
	GLboolean noFallbackAlpha;    /* GL_FALSE falls back to a supported blend */
	GLboolean guardBand;
	int       numberOfBuffers;    /* 1 is single-buffered without vsync */
	int       pixelDepth;         /* accepted but vestigial, see above */
} mgl_requests;

/* The only copy of the defaults. DESIGNATED initialisers, so adding or moving
 * a member cannot silently hand it another member's value. */
#define MGL_REQUEST_DEFAULTS            \
{                                       \
	.vertexBufferSize  = 1024,          \
	.mtBufferSize      = 4096,          \
	.textureBufferSize = MGL_DEF_TEXTURE_NAMES, \
	.windowMode        = GL_FALSE,      \
	.closeWorkbench    = GL_FALSE,      \
	.noMipMapping      = GL_TRUE,       \
	.noFallbackAlpha   = GL_FALSE,      \
	.guardBand         = GL_FALSE,      \
	.numberOfBuffers   = 1,             \
	.pixelDepth        = 24             \
}

static const mgl_requests g_req_defaults = MGL_REQUEST_DEFAULTS;
static mgl_requests       g_req          = MGL_REQUEST_DEFAULTS;

/*
 * Every mglChoose and mglProhibit request above is a library-wide static, and
 * the shared library is RESIDENT: a request outlives the program that made it,
 * so without this a later program that never calls the setter inherits the
 * previous one's choice. The values are repeated from the declarations
 * immediately above ON PURPOSE -- kept adjacent so the two cannot drift.
 *
 * STATIC, and it stays that way. MGLDeleteContext is the only caller.
 * minigl.library must not reach in here: the only functions it may call are
 * the published MGL, gl, glu and glut ones, which is why its LibOpen uses
 * mglChooseWindowMode rather than anything from this file.
 *
 * Not called mid-session either: MGLResizeContext re-enters vid_OpenDisplay
 * and re-reads g_req.numberOfBuffers, so a resize must still see what its own
 * program asked for.
 *
 * A program that exits WITHOUT deleting its context therefore still leaves the
 * requests set for the next client of a resident library. Closing that needs a
 * PUBLISHED entry point, not a back door.
 */
static void vid_ResetRequests(void)
{
	/* The z-buffer request is the one that cannot join the struct: it lives in
	 * the backend (v3d_frame.c), where its own default is 32. */
	extern int g_v3d_requested_zbuffer_bits;

	g_req = g_req_defaults;
	g_v3d_requested_zbuffer_bits = 32;
}

/* Contexts alive in the library (MGLInitContext succeeded, MGLDeleteContext
 * not yet run). The buffers every context shares -- draw.c's vertex-number
 * table and wireframe buffer, and the blank pointer sprite below -- are freed
 * only with the last one. */
static int s_live_contexts = 0;

/* ONE blank sprite for every context's window: freed only when no other
 * context is alive, since another fullscreen context's backdrop window may
 * still be showing it (vid_DeletePointer). */
static UWORD *MousePointer = 0;

/* OF: AllocVec size 8 (was 12) with MEMF_PUBLIC, and the SetPointer
 * arguments 0, 0, 0, 0 (were 1, 16, 0, 0) -- marked "OF" in the MiniGL
 * source. */
static void vid_Pointer(struct Window *window)
{
	if (!MousePointer)
	{
		MousePointer = AllocVec(8, MEMF_CLEAR|MEMF_CHIP|MEMF_PUBLIC);
	}

	if (window)         SetPointer(window, MousePointer, 0, 0, 0, 0);
}

static void vid_DeletePointer(GLcontext context, struct Window *window)
{
	if (window)         ClearPointer(window);
	/* No OTHER context alive: the caller is counted only if its init went
	 * through (a create that failed in MGLInitContext is not). */
	if (s_live_contexts - (context->LiveCounted ? 1 : 0) <= 0)
	{
		FreeVec(MousePointer);
		MousePointer = 0;
	}
}

/*
 * MGLSetPointer/MGLClearPointer are mglq3-specific extensions (not in the
 * original base MiniGL), called through the bare
 * mglSetPointer()/mglClearPointer() macros (gl.h). Thin wrappers around
 * vid_Pointer/vid_DeletePointer above. Marked "Cowcat" in mglq3's context.c.
 *
 * inputWindow, NOT v3dWindow -- the one divergence from mglq3's
 * vid_Pointer(context->w3dWindow): v3dWindow is NULL in fullscreen and for
 * bitmap contexts, so with it here vid_DeletePointer skips its ClearPointer
 * and still FreeVecs the sprite the backdrop window is displaying. inputWindow
 * is the window vid_OpenDisplay blanks the pointer on, and equals v3dWindow on
 * the windowed path, which therefore behaves identically either way.
 *
 * BOTH FLUSH FIRST. Having a real window to act on means SetPointer and
 * ClearPointer really are called, and those are intuition.library calls, which
 * cybergraphics forbids while a bitmap is locked. These are public entry
 * points reachable at any moment -- glquake's VID_Shutdown clears the pointer
 * while the context is still live -- and frame pipelining can still hold the
 * lock from the last submitted frame, which in fullscreen stalls rather than
 * returning. vid_OpenDisplay and vid_CloseDisplay need no such guard: neither
 * has a frame in flight at the point it touches the pointer.
 */
void MGLSetPointer(GLcontext context)
{
	extern void MGLFlushPendingRender(GLcontext context);

	MGLFlushPendingRender(context);
	vid_Pointer(context->inputWindow);
}

void MGLClearPointer(GLcontext context)
{
	extern void MGLFlushPendingRender(GLcontext context);

	MGLFlushPendingRender(context);
	vid_DeletePointer(context, context->inputWindow);
}

void GLScissor(GLcontext context, GLint x, GLint y, GLsizei width, GLsizei height)
{
	/* GL 1.1 4.1.2: a negative width or height is GL_INVALID_VALUE. Without
	 * this the cast below turned one into a huge unsigned rectangle, which
	 * DISABLES scissoring rather than reporting the mistake -- the opposite of
	 * what a caller passing a bad rect wants. State is left untouched. */
	if (width < 0 || height < 0)
	{
		GLFlagError(context, 1, GL_INVALID_VALUE);
		return;
	}

	/* Keep GL's own rectangle for glGetIntegerv(GL_SCISSOR_BOX): the backend
	 * copy below is top-origin and 16-bit, so it cannot be handed back. */
	context->ScissorBox[0] = x;
	context->ScissorBox[1] = y;
	context->ScissorBox[2] = (GLint)width;
	context->ScissorBox[3] = (GLint)height;

	/* Unconditional -- see this file's header comment on why the
	 * original's enabled-vs-disabled dual destination is gone. */
	context->backend.scissor_x = (v3d_u16)x;
	context->backend.scissor_y = (v3d_u16)(context->backend.height - y - height);
	context->backend.scissor_w = (v3d_u16)width;
	context->backend.scissor_h = (v3d_u16)height;
}

void MGLFlushPendingRender(GLcontext context);
static void MGLSubmitterStop(GLcontext context);
static GLboolean MGLSubmitterIsCallers(GLcontext context);

/* THE HVS DISPLAY LIST, for the flip that writes its own plane pointer.
 *
 * SCALER_DISPLIST1 holds the offset, in longwords, of the list the HVS is
 * showing; the card writes it (VideoCore.card chip.c) and, while its vertical
 * blank interrupt is live, alternates between TWO copies so its handler can
 * write the sprite position into the one not on screen. Both copies carry the
 * plane's pixel address, so both have to be written.
 *
 * Little-endian, where the 68k is not. */
#define MGL_HVS_DISPLIST1   0xf2400024UL
#define MGL_HVS_DISPLIST    0xf2404000UL
#define MGL_HVS_WORDS       24          /* searched for the address word */

static ULONG mgl_hvs_rd(ULONG addr)
{
	ULONG v = *(volatile ULONG *)addr;

	return ((v & 0x000000FFUL) << 24) | ((v & 0x0000FF00UL) << 8)
	     | ((v & 0x00FF0000UL) >> 8)  | ((v & 0xFF000000UL) >> 24);
}

static void mgl_hvs_wr(ULONG addr, ULONG v)
{
	*(volatile ULONG *)addr =
		  ((v & 0x000000FFUL) << 24) | ((v & 0x0000FF00UL) << 8)
		| ((v & 0x00FF0000UL) >> 8)  | ((v & 0xFF000000UL) >> 24);
}

/* Finds the list copies and the index of the plane's address word, by looking
 * for the word that ALREADY holds the buffer on display. Called once, right
 * after the show-each-buffer dance, where Buffers[0] is displayed and
 * BufVmembase[0] is known.
 *
 * Nothing here is assumed: the index is 6 on a scaled screen and 5 on a native
 * one, and the offsets come from the card's buddy allocator, so they differ
 * from session to session. A failure to match leaves hvsLists 0, and the flip
 * keeps calling ChangeScreenBuffer. */
static void mgl_FindPlaneWord(GLcontext context)
{
	ULONG want = 0xc0000000UL | context->BufVmembase[0];
	int   tries, w, i;

	context->hvsLists = 0;
	context->hvsAddrWord = 0;

	/* Both copies, which only show up either side of a blank. */
	for (tries = 0; tries < 8 && context->hvsLists < 2; tries++)
	{
		ULONG off = mgl_hvs_rd(MGL_HVS_DISPLIST1);
		int   have = 0;

		for (i = 0; i < context->hvsLists; i++)
			if (context->hvsList[i] == off)
				have = 1;
		if (!have)
			context->hvsList[context->hvsLists++] = off;
		WaitTOF();
	}

	/* The word that names the displayed buffer, and only the copies where it
	 * does. Another screen's list can be shown during the sampling above, and
	 * its offset must not be kept: the pool is shared, so writing into a plane
	 * that is not ours would corrupt that screen. */
	for (w = 0; w < MGL_HVS_WORDS; w++)
	{
		ULONG mine[2];
		int   n = 0;

		for (i = 0; i < context->hvsLists; i++)
			if (mgl_hvs_rd(MGL_HVS_DISPLIST
			               + (context->hvsList[i] + w) * 4) == want)
				mine[n++] = context->hvsList[i];

		if (n > 0)
		{
			for (i = 0; i < n; i++)
				context->hvsList[i] = mine[i];
			context->hvsLists = n;
			context->hvsAddrWord = w;
			break;
		}
	}

	if (!context->hvsAddrWord)
	{
		context->hvsLists = 0;
		D(("vid_OpenDisplay: no HVS plane word matches %lx -- flips stay with ChangeScreenBuffer\n",
		   (ULONG)want));
	}
	else
		D(("vid_OpenDisplay: HVS plane word +%ld in %ld list(s)\n",
		   (LONG)context->hvsAddrWord, (LONG)context->hvsLists));
}

/* Show the frame before this one rather than the one just submitted, so the
 * flip costs no render wait. One frame of latency; 0 restores the in-step
 * flip without reverting anything. */
#ifndef MGLV3D_FLIP_ONE_BEHIND
#define MGLV3D_FLIP_ONE_BEHIND 1
#endif

/*
 * VideoCore.card below 2.0 has no vertical blank interrupt, so rtg.library
 * serves its double-buffer list and the tasks in WaitBOVP/WaitTOF through the
 * card's WaitVerticalSync, which spins the HVS line counter over the PiStorm
 * bridge and burns up to a field per wait. On such a card sync and
 * multi-buffering are FORCED OFF -- mglEnableSync and mglChooseNumberOfBuffers
 * cannot ask for them back, because the two places that honour those requests
 * both consult this.
 *
 * Read once from the library list without opening the card. Anything other
 * than a version of 2 or more counts as old, a card that is not there
 * included: single-buffered without sync is the configuration that always
 * works, so it is the safe answer when the version cannot be had.
 */
static int mglv3d_CardHasVBlankIrq(void)
{
	static int s_cached = -1;

	if (s_cached < 0)
	{
		struct Library *card;
		LONG ver = -1;

		Forbid();
		card = (struct Library *)FindName(&SysBase->LibList,
		                                  (STRPTR)"VideoCore.card");
		if (card)
			ver = (LONG)card->lib_Version;
		Permit();

		s_cached = (ver >= 2) ? 1 : 0;

		/* An old card is a configuration, not a fault, so this is D() and a
		 * shipping build clamps silently. A logging build prints what was
		 * actually read, which is what tells -1 -- the card not in the
		 * library list -- apart from a genuinely old one. */
		if (!s_cached)
			D(("MiniGLV3D: VideoCore.card version %ld (<2, or not found) -- "
			   "sync and multi-buffering forced off\n", ver));
	}

	return s_cached;
}

/* DoSync is what the application asked for; SyncWait is whether the frame
 * actually waits.
 *
 * ONLY SINGLE BUFFERING WAITS. Two buffers or more already wait for a blank
 * inside the flip, so honouring mglEnableSync there as well syncs twice per
 * frame and halves the rate. Fullscreen only, too: a window is presented with
 * a blit and has no viewport of its own.
 *
 * Called from every path that changes DoSync or the buffer count -- all of
 * them cold -- so the frame reads one boolean. */
static void mgl_ResolveSyncWait(GLcontext context)
{
	context->SyncWait = (context->DoSync
	                     && mglv3d_CardHasVBlankIrq()
	                     && context->NumBuffers < 2
	                     && context->v3dScreen != NULL
	                     && context->v3dBitMap == NULL) ? GL_TRUE : GL_FALSE;

	/* Buffering WITHOUT sync: write the plane pointer and carry on, which
	 * tears and does not wait. Only where the layout was found -- otherwise
	 * the flip goes through ChangeScreenBuffer and is synced whatever was
	 * asked for, because that call has no unsynced form. */
	context->ImmediateFlip = (context->NumBuffers >= 2
	                          && !context->DoSync
	                          && context->hvsAddrWord != 0
	                          && !context->hvsLost) ? GL_TRUE : GL_FALSE;

	/* Showing the frame before this one needs a third buffer to render into,
	 * and only our own plane write gains anything: ChangeScreenBuffer is
	 * refresh-locked, so there is no render wait to hide behind it. */
	context->FlipBehind = (MGLV3D_FLIP_ONE_BEHIND
	                       && context->NumBuffers == 3
	                       && context->ImmediateFlip) ? GL_TRUE : GL_FALSE;
}

static void vid_CloseDisplay(GLcontext context, GLboolean keep_backend)
{
	/* The submit task goes before the display does: collect whatever frame is
	 * in flight -- which is what releases the lock it holds, inside the task
	 * -- and then wind the task down. Both are no-ops on the vid_OpenDisplay
	 * failure path, where no task exists yet.
	 *
	 * The collect runs from any task: it busy-waits for the render and claims
	 * the release under Forbid, and the display must not go while a render
	 * still writes into it. The STOP only from the task that owns it, as in
	 * vid_CloseWindow: it waits on the owner's reply port and signals, so a
	 * fullscreen context deleted from another task hung there for good. Such
	 * a context keeps its submit task instead, as a window context does. */
	MGLFlushPendingRender(context);
	if (MGLSubmitterIsCallers(context))
		MGLSubmitterStop(context);

#ifdef MGLV3D_FRAMEPROF
	mglv3d_fp_close();
#endif

	if (context->bitmapLock)
	{
		UnLockBitMap(context->bitmapLock);
		context->bitmapLock = NULL;
	}

	/* Outstanding flips name buffers that are about to be freed, so every one
	 * of them is collected before they are. */
	if (context->dbufPort)
	{
		while (context->flipsOut > 0)
		{
			WaitPort(context->dbufPort);
			while (context->flipsOut > 0 && GetMsg(context->dbufPort) != NULL)
				context->flipsOut--;
		}
	}

	/* Double buffering: put Buffers[0] (the screen's own bitmap) back on
	 * display before freeing -- the original's own teardown order
	 * (MiniGL/src/context.c:182-192). Nothing is rendering into either
	 * buffer here: MGLSwitchDisplay waits for every render before it
	 * returns in this mode. Both pointers are NULL in single-buffer mode
	 * and after a failed allocation. BufNr is the back buffer, so
	 * Buffers[1] is on display exactly when BufNr is 0. */
	if (context->Buffers[0])
	{
		/* ONE attempt, not a retry loop: FALSE means Intuition will not swap
		 * buffers right now because menus or gadgets are active, so looping
		 * would spin for as long as that lasts. The restore is tidiness --
		 * intuition.doc says the original buffer need not be put back before
		 * freeing -- so a refusal is not worth waiting for. */
		if (context->ShownNr != 0)
		{
			context->Buffers[0]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = NULL;
			(void)ChangeScreenBuffer(context->v3dScreen, context->Buffers[0]);
		}
		FreeScreenBuffer(context->v3dScreen, context->Buffers[0]);
		context->Buffers[0] = NULL;
	}
	if (context->Buffers[1])
	{
		FreeScreenBuffer(context->v3dScreen, context->Buffers[1]);
		context->Buffers[1] = NULL;
	}
	if (context->Buffers[2])
	{
		FreeScreenBuffer(context->v3dScreen, context->Buffers[2]);
		context->Buffers[2] = NULL;
	}
	context->NumBuffers = 0;
	context->BufNr = 0;
	context->ShownNr = 0;

	if (context->dbufPort)
	{
		DeleteMsgPort(context->dbufPort);
		context->dbufPort = NULL;
	}

	/* Single-buffered again, so an enabled mglEnableSync waits once more. */
	mgl_ResolveSyncWait(context);

	/* keep_backend (MGLResizeContext): the textures and the backend, with
	 * all its render state, survive; v3d_context_resize reallocates only the
	 * size-dependent part when the display reopens. */
	if (!keep_backend)
	{
		tex_FreeTextures(context);
		v3d_context_free(&context->device, &context->backend);
	}

	/* Backdrop window opened purely for MGLMainLoop's IDCMP input (see
	 * vid_OpenDisplay's own comment) -- v3dWindow stays NULL for the
	 * whole fullscreen session, so vid_DeletePointer(v3dWindow) below
	 * never actually clears a pointer from it (skips via its own NULL
	 * check); it only frees the shared MousePointer sprite, when no other
	 * context is alive.
	 * inputWindow is the real window whose pointer vid_Pointer() actually
	 * blanked -- ClearPointer it directly here.
	 * MUST close inputWindow BEFORE CloseScreen below: it's a child
	 * window of v3dScreen (WA_CustomScreen) -- AmigaOS requires every
	 * window on a screen to close before the screen itself can, so
	 * closing it AFTER CloseScreen leaves CloseScreen silently failing,
	 * stranding both the window and the screen open. */
	if (context->inputWindow)
	{
		ClearPointer(context->inputWindow);
		CloseWindow(context->inputWindow);
		context->inputWindow = NULL;
	}

	vid_DeletePointer(context, context->v3dWindow);
	if (context->v3dWindow) CloseWindow(context->v3dWindow);

	if (context->v3dScreen) CloseScreen(context->v3dScreen);
	context->v3dWindow = NULL;
	context->v3dScreen = NULL;

	if (context->CloseWorkbench == GL_TRUE) OpenWorkBench();
}

/* Fullscreen path. v3dWindow stays NULL: the backdrop window opened below
 * for input is context->inputWindow.
 *
 * The screen's bitmap is never locked here. The cybergraphics.library
 * autodoc (LockBitMapTagList, NOTES) says "DON'T lock the bitmap longer
 * than for one frame. DON'T use any library calls while the bitmap is
 * locked!", and LBMI_BASEADDRESS is only valid inside the lock, so the
 * address cannot be cached after unlocking either. A lock held for the
 * whole open-to-close session hangs once the backdrop window is opened on
 * the same screen, whichever of the two comes first. gl_FramePresent
 * locks fresh immediately before each frame's render instead, and
 * MGLFlushPendingRender unlocks after waiting for that render. */
static GLboolean vid_OpenDisplay(GLcontext context, int w, int h, GLboolean keep_backend)
{
	ULONG modeID;
	ULONG errorCode;
	ULONG realDepth;
	int ret;

	if (!context)
	    return GL_FALSE;

	/* Capture the request, then CONSUME it. The capture is what lets the close
	 * path reopen the Workbench only if this context is the one that closed it.
	 * Clearing the static is what stops the carry-over, and it has to happen
	 * HERE rather than in MGLInit: MGLInit is not in the dispatch table, so a
	 * library client cannot call it -- ioq3 and glquakelib say so outright and
	 * skip it, and the resident library is what the games actually run on. So
	 * one request applies to the next display opened and no further. */
	context->CloseWorkbench = g_req.closeWorkbench;
	g_req.closeWorkbench = GL_FALSE;
	if (context->CloseWorkbench == GL_TRUE)
	    CloseWorkBench();

	D(("vid_OpenDisplay: enter, w=%ld h=%ld g_req.pixelDepth=%ld\n", (LONG)w, (LONG)h, (LONG)g_req.pixelDepth));

	/* No CYBRBIDTG_PixelFormat-style tag exists in this SDK, so there's no
	 * way to ask BestCModeIDTags for a specific pixel/channel order --
	 * walk the WHOLE display database via NextDisplayInfo (graphics.library)
	 * until we find a mode that's actually PIXFMT_BGRA32 at the requested
	 * size, or run out of modes entirely. Per NextDisplayInfo's own
	 * autodoc, passing INVALID_ID begins iteration from the START of the
	 * database. IsCyberModeID guards GetCyberIDAttr from being asked about
	 * a non-CyberGraphX (e.g. native chipset) mode ID, where
	 * CYBRIDATTR_PIXFMT isn't meaningful. */
	D(("vid_OpenDisplay: searching for a %ldx%ld PIXFMT_BGRA32 ModeID\n", (LONG)w, (LONG)h));

	modeID = NextDisplayInfo(INVALID_ID);

	while (modeID != INVALID_ID)
	{
		if (IsCyberModeID(modeID))
		{
			ULONG pixfmt = GetCyberIDAttr(CYBRIDATTR_PIXFMT, modeID);
			ULONG mw = GetCyberIDAttr(CYBRIDATTR_WIDTH, modeID);
			ULONG mh = GetCyberIDAttr(CYBRIDATTR_HEIGHT, modeID);

			if (pixfmt == PIXFMT_BGRA32 && mw == (ULONG)w && mh == (ULONG)h)
				break;
		}

		modeID = NextDisplayInfo(modeID);
	}

	if (modeID == INVALID_ID)
	{
		E(("vid_OpenDisplay: no %ldx%ld PIXFMT_BGRA32 ModeID found\n", (LONG)w, (LONG)h));
		D(("vid_OpenDisplay: no usable ModeID found\n"));
		return GL_FALSE;
	}

	D(("vid_OpenDisplay: found ModeID 0x%08lx\n", (ULONG)modeID));

	/*
	 * SA_Depth never comes from the caller-supplied g_req.pixelDepth -- that
	 * is just whatever the last mglChoosePixelDepth() call happened to
	 * pass, and a value deeper than the mode's own depth (32 against the 24
	 * this mode reports) can make OpenScreenTags fail with OSERR_TOODEEP
	 * (see g_req.pixelDepth's own declaration comment above). Read the ACTUAL depth of the mode just found instead --
	 * matches the mode unconditionally, regardless of what any GL client
	 * asked mglChoosePixelDepth() for.
	 */
	realDepth = GetCyberIDAttr(CYBRIDATTR_DEPTH, modeID);
	D(("vid_OpenDisplay: mode's real depth=%ld (g_req.pixelDepth was %ld, now ignored)\n",
	   (LONG)realDepth, (LONG)g_req.pixelDepth));

	/*
	 * DEPTH LADDER. SA_Depth asks for COLOUR depth, and the search above
	 * accepted this mode only because it is PIXFMT_BGRA32 -- 24 bits of RGB
	 * plus 8 of alpha -- so 24 is what it carries, whatever a graphics
	 * library reports for it. CyberGraphX reports 24 and agrees; a newer
	 * rtg.library reports 32 because it counts the alpha, and OpenScreenTags
	 * refuses that as deeper than the hardware supports (OSERR_TOODEEP).
	 *
	 * So ask for 24, and on OSERR_TOODEEP only, fall back to the mode's
	 * reported depth and then to 32. Never below 24: this driver renders into
	 * a 4-bytes-per-pixel surface and vid_AdoptBitMap rejects anything less,
	 * so a 16-bit screen would fail later and less clearly.
	 *
	 * Any other error is not about depth, so it stops the ladder rather than
	 * repeating a doomed call three times.
	 */
	{
		ULONG tries[3];
		int   ntries = 0, i;

		tries[ntries++] = 24;
		if (realDepth != 24) tries[ntries++] = realDepth;
		if (realDepth != 32) tries[ntries++] = 32;

		for (i = 0; i < ntries; i++)
		{
			errorCode = 0;
			context->v3dScreen = OpenScreenTags(NULL,
				SA_Depth,      tries[i],
				SA_DisplayID,  modeID,
				SA_Width,      (ULONG)w,
				SA_Height,     (ULONG)h,
				SA_ErrorCode,  (ULONG)&errorCode,
				SA_ShowTitle,  FALSE,
				SA_Draggable,  FALSE,
				TAG_DONE);

			if (context->v3dScreen)
			{
				if (i > 0)
					E(("vid_OpenDisplay: opened at SA_Depth=%ld after the mode's reported %ld was refused\n",
					   (LONG)tries[i], (LONG)realDepth));
				break;
			}

			D(("vid_OpenDisplay: OpenScreenTags SA_Depth=%ld FAILED, modeID=%08lx errorCode=%ld\n",
			   (LONG)tries[i], (ULONG)modeID, (LONG)errorCode));

			if (errorCode != OSERR_TOODEEP)
				break;
		}
	}

	if (!context->v3dScreen)
	{
		E(("vid_OpenDisplay: OpenScreenTags FAILED, modeID=%08lx errorCode=%ld -- returning GL_FALSE\n", (ULONG)modeID, (LONG)errorCode));
		D(("vid_OpenDisplay: OpenScreenTags failed, modeID=%08lx errorCode=%ld\n", (ULONG)modeID, (LONG)errorCode));
		return GL_FALSE;
	}
	D(("vid_OpenDisplay: OpenScreenTags OK, modeID=%08lx\n", (ULONG)modeID));

	/* keep_backend reuses the backend context and only resizes its
	 * size-dependent pools, so textures and driver state survive a
	 * resolution change (MGLResizeContext); a fresh open builds it. */
	ret = keep_backend
	    ? v3d_context_resize(&context->backend, &context->device, (v3d_u16)w, (v3d_u16)h)
	    : v3d_context_init(&context->backend, &context->device, (v3d_u16)w, (v3d_u16)h);

	if (ret != 0)
	{
		E(("vid_OpenDisplay: v3d_context_init/resize FAILED, ret=%ld -- returning GL_FALSE\n", (LONG)ret));
		D(("vid_OpenDisplay: v3d_context_init failed, ret=%ld\n", (LONG)ret));
		goto Duh;
	}
	D(("vid_OpenDisplay: v3d_context_init OK\n"));

	/* Never lock here at all (see this function's header comment): no lock
	 * is held while the window opens. context->bitmapLock/vmembase stay
	 * NULL/0 here; gl_FramePresent locks fresh immediately before it needs
	 * the address. Double buffering below uses the same per-frame lock. */
	context->bitmapLock = NULL;
	context->vmembase = 0;
	context->bprow = 0;
	context->Buffers[0] = NULL;
	context->Buffers[1] = NULL;
	context->Buffers[2] = NULL;
	context->NumBuffers = 0;
	context->BufNr = 0;

	/* Double buffering with vsync, when the program asked for 2 or 3
	 * buffers (mglChooseNumberOfBuffers) -- the original MiniGL's own
	 * AllocScreenBuffer pattern (MiniGL/src/context.c:465-501).
	 * Buffers[0] wraps the screen's own bitmap, already visible;
	 * Buffers[1] is a second, same-size bitmap. BufNr=1: the first frame
	 * renders into Buffers[1] while Buffers[0] stays on display.
	 *
	 * A third buffer is allocated when one was asked for, and it is what makes
	 * the asynchronous flip worth having: the SafeMessage for a buffer arrives
	 * a field after the swap, so with only two buffers the frame has nowhere to
	 * render while it waits for one. With three it renders into a buffer
	 * displaced a whole flip ago and waits for nothing.
	 *
	 * If either buffer can't be allocated, carry on single-buffered rather
	 * than failing the whole context -- MGLResizeContext ignores this
	 * function's result, and a game that runs without vsync beats one that
	 * doesn't start.
	 *
	 * Fullscreen only: windowed mode renders single-buffer whatever was
	 * asked for. */
	if (g_req.numberOfBuffers >= 2 && mglv3d_CardHasVBlankIrq())
	{
		context->Buffers[0] = AllocScreenBuffer(context->v3dScreen, NULL, SB_SCREEN_BITMAP);
		if (context->Buffers[0])
			context->Buffers[1] = AllocScreenBuffer(context->v3dScreen, NULL, 0);
		/* A third only if asked for, and its failure is not fatal: two is a
		 * working configuration, so fall back to it rather than to one. */
		if (context->Buffers[1] && g_req.numberOfBuffers >= 3)
			context->Buffers[2] = AllocScreenBuffer(context->v3dScreen, NULL, 0);

		if (context->Buffers[0] && context->Buffers[1])
		{
			struct RastPort backrp;
			int b;

			context->NumBuffers = context->Buffers[2] ? 3 : 2;

			/* AllocScreenBuffer's own bitmap isn't guaranteed clear, and a
			 * first frame that loads color instead of clearing would show
			 * whatever that memory held. The original cleared every buffer
			 * at open too (MiniGL/src/context.c:584-592). Nothing is locked
			 * here, so this library call is allowed. Buffers[0] is the
			 * screen's own and already displayed. */
			InitRastPort(&backrp);
			for (b = 1; b < context->NumBuffers; b++)
			{
				backrp.BitMap = context->Buffers[b]->sb_BitMap;
				FillPixelArray(&backrp, 0, 0, (UWORD)context->v3dScreen->Width,
					(UWORD)context->v3dScreen->Height, 0x00000000);
			}

			/* THE PORT ONLY AT THREE BUFFERS OR MORE. With the port the flip is
			 * asynchronous and its SafeMessage arrives a field after the swap; a
			 * two-buffer frame has nowhere to render while it waits for one, so it
			 * pays a field the synchronous call spends inside itself and the rate
			 * halves. Three buffers have somewhere to go, and wait for nothing.
			 *
			 * No port leaves mn_ReplyPort NULL and the flip synchronous, which is
			 * the right answer for two and an acceptable one for three, so a
			 * failure here is not worth refusing the display for. */
			context->flipsOut = 0;
			context->BufRenderPending[0] = GL_FALSE;
			context->BufRenderPending[1] = GL_FALSE;
			context->BufRenderPending[2] = GL_FALSE;
			context->PendingShow = -1;
			context->hvsLost = GL_FALSE;
			if (context->NumBuffers >= 3)
			{
				context->dbufPort = CreateMsgPort();
				if (!context->dbufPort)
					D(("vid_OpenDisplay: no flip port -- ChangeScreenBuffer stays synchronous\n"));
			}

			context->BufNr = 1;
			context->ShownNr = 0;
			mgl_ResolveSyncWait(context);
			D(("vid_OpenDisplay: %ld buffers (%ld requested)\n",
			   (LONG)context->NumBuffers, (LONG)g_req.numberOfBuffers));
		}
		else
		{
			D(("vid_OpenDisplay: AllocScreenBuffer failed (0=%lx 1=%lx) -- continuing single-buffered\n",
			   (ULONG)context->Buffers[0], (ULONG)context->Buffers[1]));
			if (context->Buffers[0])
			{
				FreeScreenBuffer(context->v3dScreen, context->Buffers[0]);
				context->Buffers[0] = NULL;
			}
			if (context->Buffers[2])
			{
				FreeScreenBuffer(context->v3dScreen, context->Buffers[2]);
				context->Buffers[2] = NULL;
			}
		}
	}

	GLScissor(context, 0, 0, w, h);

	vid_Pointer(context->v3dWindow);

	D(("vid_OpenDisplay: opened %ldx%ld, tilesX=%ld tilesY=%ld\n",
	   (LONG)context->v3dScreen->Width, (LONG)context->v3dScreen->Height,
	   (LONG)context->backend.frame.tilesX, (LONG)context->backend.frame.tilesY));

	/* Always open a borderless backdrop window on this fullscreen screen,
	 * purely for IDCMP input -- a bare Screen has no message port of its
	 * own. It becomes context->inputWindow, which MGLMainLoop (others.c)
	 * reads and MGLGetWindowHandle/MGLGetInputWindowHandle return. NOT
	 * assigned to context->v3dWindow (that field means "true windowed
	 * RENDERING mode, v3dBitMap is the real render target" throughout this
	 * codebase -- setting it here would wrongly flip every v3dWindow-fork
	 * elsewhere). Failure here is non-fatal -- the screen still renders;
	 * only input through this window is lost. */
	{
		struct TagItem BackdropWinTags[8];

		BackdropWinTags[0].ti_Tag  = WA_CustomScreen;
		BackdropWinTags[0].ti_Data = (ULONG)context->v3dScreen;
		BackdropWinTags[1].ti_Tag  = WA_Width;
		BackdropWinTags[1].ti_Data = (ULONG)context->v3dScreen->Width;
		BackdropWinTags[2].ti_Tag  = WA_Height;
		BackdropWinTags[2].ti_Data = (ULONG)context->v3dScreen->Height;
		BackdropWinTags[3].ti_Tag  = WA_Left;
		BackdropWinTags[3].ti_Data = 0;
		BackdropWinTags[4].ti_Tag  = WA_Top;
		BackdropWinTags[4].ti_Data = 0;
		BackdropWinTags[5].ti_Tag  = WA_Title;
		BackdropWinTags[5].ti_Data = (ULONG)NULL;
		BackdropWinTags[6].ti_Tag  = WA_Flags;
		BackdropWinTags[6].ti_Data = WFLG_ACTIVATE | WFLG_BORDERLESS | WFLG_BACKDROP | WFLG_REPORTMOUSE | WFLG_RMBTRAP;
		BackdropWinTags[7].ti_Tag  = TAG_DONE;
		BackdropWinTags[7].ti_Data = 0;

		context->inputWindow = OpenWindowTagList(NULL, BackdropWinTags);
		if (!context->inputWindow)
		{
			/* Not fatal: the context is returned and rendering works, only the
			 * input path is lost. Said out loud rather than left to a debug
			 * build, where D() compiles to nothing. */
			D(("Warning: input window could not be opened; MGLMainLoop and the\n"
			       "         keyboard and mouse callbacks will receive no events\n"));
			D(("vid_OpenDisplay: backdrop OpenWindowTagList failed (not fatal, MGLMainLoop just won't work)\n"));
		}
		else
		{
			D(("vid_OpenDisplay: backdrop input window opened OK\n"));

			/* vid_Pointer(context->v3dWindow) above (always NULL in
			 * fullscreen) only allocates the blank pointer. Intuition
			 * shows a normal mouse pointer for this window unless told
			 * otherwise -- blank it the same way, matching the original
			 * "no visible pointer in fullscreen" behavior. */
			vid_Pointer(context->inputWindow);
		}
	}

	/* Seed vmembase/bprow, exactly as vid_OpenWindow and vid_AdoptBitMap do:
	 * the first frame's render CL is built before any lock has happened, and
	 * the submit task verifies the pair inside its own lock every frame. Probe
	 * only, never held. */
	{
		struct BitMap *seed = (context->NumBuffers >= 2)
			? context->Buffers[context->BufNr]->sb_BitMap
			: context->v3dScreen->RastPort.BitMap;
		APTR probe = LockBitMapTags(seed,
			LBMI_BYTESPERROW, (ULONG)&context->bprow,
			LBMI_BASEADDRESS, (ULONG)&context->vmembase,
			TAG_DONE);

		if (!probe)
		{
			E(("vid_OpenDisplay: seed LockBitMapTags failed\n"));
			goto Duh;
		}
		UnLockBitMap(probe);

		/* Both buffers' pairs, so the flip needs no lock of its own. */
		if (context->NumBuffers >= 2)
		{
			int b;

			/* A ScreenBuffer's base is not settled until CGX has had to display
			 * it: AllocScreenBuffer can hand back a system-RAM bitmap, promoted
			 * into video memory on first use, so reading the pair at allocation
			 * caches an address the GPU never writes to. Show each one first --
			 * one refresh each, once -- ending on Buffers[0], which ShownNr 0
			 * says is the displayed one. */
			for (b = context->NumBuffers - 1; b >= 0; b--)
			{
				context->Buffers[b]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = NULL;
				ChangeScreenBuffer(context->v3dScreen, context->Buffers[b]);
			}

			for (b = 0; b < context->NumBuffers; b++)
			{
				APTR p = LockBitMapTags(context->Buffers[b]->sb_BitMap,
					LBMI_BYTESPERROW, (ULONG)&context->BufBprow[b],
					LBMI_BASEADDRESS, (ULONG)&context->BufVmembase[b],
					TAG_DONE);
				if (!p)
				{
					E(("vid_OpenDisplay: buffer %ld LockBitMapTags failed\n", (LONG)b));
					goto Duh;
				}
				UnLockBitMap(p);
			}

			/* One source for the pair, so the first frame cannot disagree with
			 * every frame after it: the seed probe above proves the bitmap is
			 * lockable and serves single buffering, but double buffering takes
			 * the same cache entry the flip will. */
			context->vmembase = context->BufVmembase[context->BufNr];
			context->bprow    = context->BufBprow[context->BufNr];

			/* Buffers[0] is on display and its base is known, which is what
			 * the search matches against. */
			mgl_FindPlaneWord(context);
			mgl_ResolveSyncWait(context);
		}
	}

	D(("vid_OpenDisplay: exit OK\n"));

	return GL_TRUE;

Duh:
	E(("vid_OpenDisplay: Duh -- opening of fullscreen display failed\n"));
	E(("Error: opening of fullscreen display failed\n"));
	vid_CloseDisplay(context, GL_FALSE);
	return GL_FALSE;
}

/*
 * The byte order V3D's RGBA8 colour store has to write into this bitmap:
 * 0 = B,G,R,A (r_b_swap on; PIXFMT_BGRA32), 1 = R,G,B,A (r_b_swap off;
 * PIXFMT_RGBA32), -1 = neither (ARGB32, ABGR32, 15/16/24-bit, or not a CGX
 * bitmap). The store as used here can swap R and B but not move alpha to the
 * front, so the alpha-first layouts keep the B,G,R,A store they always had.
 */
/* r_b_swap for the colour buffer's tile stores and loads (TargetRGBA). */
#define MGLV3D_RBSWAP(context) ((context)->TargetRGBA ? FALSE : TRUE)

static int vid_TargetOrder(struct BitMap *bm)
{
	ULONG fmt;

	if (!GetCyberMapAttr(bm, CYBRMATTR_ISCYBERGFX))
		return -1;
	fmt = GetCyberMapAttr(bm, CYBRMATTR_PIXFMT);
	if (fmt == PIXFMT_BGRA32)
		return 0;
	if (fmt == PIXFMT_RGBA32)
		return 1;
	return -1;
}

static void vid_CloseWindow(GLcontext context)
{
	D(("vid_CloseWindow: entry, bitmapLock=%lx\n", (ULONG)context->bitmapLock));

	/* The submit task goes first, exactly as in vid_CloseDisplay: collect the
	 * frame in flight, then wind the task down. Every context shape gets one
	 * at its first present (MGLSubmitterStart), so a window or bitmap context
	 * that skipped this left the task running -- its 16 KB stack, its
	 * timer.device request and three signals of the application's task --
	 * on every delete, and after about five contexts the application had no
	 * signals left for a new submitter and every frame was dropped. No-ops on
	 * the open-failure paths, where no task exists yet.
	 *
	 * The collect runs from any task: it busy-waits for the render and claims
	 * the release under Forbid, and the bitmap and the backend must not go
	 * while a render still uses them. The STOP only from the task that owns
	 * the submit task -- the one that presented first: it waits on the
	 * owner's reply port and signals and frees them, so from any other task
	 * it would hang (the reply goes to the owner) or free that task's bits. A
	 * context deleted from another task than the one that drew with it keeps
	 * its submit task, as every one did before. */
	MGLFlushPendingRender(context);
	if (MGLSubmitterIsCallers(context))
		MGLSubmitterStop(context);

	if (context->bitmapLock)
	{
		UnLockBitMap(context->bitmapLock);
		context->bitmapLock = NULL;
	}
	D(("vid_CloseWindow: after bitmapLock unlock\n"));


	tex_FreeTextures(context);
	D(("vid_CloseWindow: after tex_FreeTextures\n"));


	v3d_context_free(&context->device, &context->backend);
	D(("vid_CloseWindow: after v3d_context_free\n"));


	/* Both guarded on ExternalWindow: with MGLCreateContextFromWindow the
	 * window is the application's and its screen was never locked by us.
	 * Closing a window the host still owns, or decrementing a pubscreen lock
	 * we never took, corrupts state outside this process. Everything else
	 * below is ours and is freed either way. */
	if (context->v3dWindow && !context->ExternalWindow)   CloseWindow(context->v3dWindow);
	D(("vid_CloseWindow: after CloseWindow (external=%ld)\n", (LONG)context->ExternalWindow));


	if (context->v3dScreen && !context->ExternalWindow)   UnlockPubScreen(NULL, context->v3dScreen);
	D(("vid_CloseWindow: after UnlockPubScreen\n"));

	/* Guarded on ExternalBitMap: with MGLCreateContextFromBitMap
	 * the render target is the APPLICATION's bitmap, not one we allocated.
	 * Note this is a different split from ExternalWindow above -- an adopted
	 * WINDOW still uses an offscreen bitmap that IS ours and must be freed. */
	if (context->v3dBitMap && !context->ExternalBitMap)   FreeBitMap(context->v3dBitMap);
	D(("vid_CloseWindow: after FreeBitMap\n"));

	if (context->v3dRastPort) free(context->v3dRastPort);
	D(("vid_CloseWindow: after free(v3dRastPort)\n"));

	context->v3dWindow = NULL;
	context->v3dScreen = NULL;
	context->v3dBitMap = NULL;
	context->v3dRastPort = NULL;
	context->inputWindow = NULL;
	D(("vid_CloseWindow: exit\n"));
}

static GLboolean vid_OpenWindow(GLcontext context, int w, int h)
{
	int ret;

	struct TagItem OpenWinTags[] =
	{
		{WA_PubScreen,           0},
		{WA_InnerWidth,          0},
		{WA_InnerHeight,         0},
		{WA_Left,                30},
		{WA_Top,                 30},
		{WA_Title,               (ULONG)"MiniGLV3D Display"},
		{WA_DragBar,             TRUE},
		{WA_DepthGadget,         TRUE},
		{WA_Flags,               WFLG_ACTIVATE|WFLG_REPORTMOUSE|WFLG_RMBTRAP},
		{TAG_DONE,               0}
	};

	if (!context)
	    return GL_FALSE;

	context->v3dScreen = LockPubScreen(NULL);
	if (!context->v3dScreen) return GL_FALSE;

	OpenWinTags[0].ti_Data = (ULONG)context->v3dScreen;
	OpenWinTags[1].ti_Data = (ULONG)w;
	OpenWinTags[2].ti_Data = (ULONG)h;

	context->v3dWindow = OpenWindowTagList(NULL, OpenWinTags);
	if (!context->v3dWindow) goto Duh;

	/* 32-bit, not the original's 8-bit -- V3D writes RGBA8 directly with
	 * no format-conversion step (see this file's header comment). */
	context->v3dBitMap = AllocBitMap((ULONG)w, (ULONG)h, 32, BMF_MINPLANES|BMF_DISPLAYABLE,
		context->v3dWindow->RPort->BitMap);
	if (!context->v3dBitMap) goto Duh;

	/* An RGBA32 screen's friend bitmap is R,G,B,A: store without the swap.
	 * Anything else keeps the B,G,R,A store it always had. */
	context->TargetRGBA = (vid_TargetOrder(context->v3dBitMap) == 1) ? GL_TRUE : GL_FALSE;

	context->v3dRastPort = malloc(sizeof(struct RastPort));
	if (!context->v3dRastPort)
	{
		E(("Error: unable to allocate rastport memory\n"));
		goto Duh;
	}

	InitRastPort(context->v3dRastPort);
	context->v3dRastPort->BitMap = context->v3dBitMap;

	ret = v3d_context_init(&context->backend, &context->device, (v3d_u16)w, (v3d_u16)h);
	if (ret != 0) goto Duh;

	/* Probe only, don't hold: gl_FramePresent's real per-frame lock (see
	 * its own comment) locks this same v3dBitMap every frame, on the SAME
	 * context->bitmapLock field. Locking a bitmap that's already held, with
	 * no unlock in between, is exactly the "holding a LockBitMapTags hold
	 * across another library call" hang this project's own vid_OpenDisplay
	 * comment already documents for fullscreen mode. So: lock, confirm it
	 * succeeds (and pick up bprow/vmembase), unlock immediately, leaving
	 * the REAL per-frame lock entirely to gl_FramePresent. */
	{
		void *probe = LockBitMapTags(context->v3dBitMap,
			LBMI_BYTESPERROW, (ULONG)&context->bprow,
			LBMI_BASEADDRESS, (ULONG)&context->vmembase,
			TAG_DONE);
		if (!probe) goto Duh;
		UnLockBitMap(probe);
	}

	GLScissor(context, 0, 0, w, h);

	/* Real windowed mode: the same real window serves both rendering
	 * (v3dWindow) and MGLMainLoop's IDCMP input needs (inputWindow) --
	 * see context.h's own field comment. */
	context->inputWindow = context->v3dWindow;

	return GL_TRUE;

Duh:
	E(("Error: opening of windowed display failed\n"));
	vid_CloseWindow(context);
	return GL_FALSE;
}

/*
 * vid_OpenWindow's twin for a window the APPLICATION already opened
 * (MGLCreateContextFromWindow). Everything below the window is
 * identical -- same off-screen 32-bit bitmap, same rastport, same backend init,
 * same probe lock -- so the per-frame present path needs no changes at all.
 *
 * Two things it must NOT do, and both would be silent corruption rather than a
 * visible failure:
 *   - no OpenWindowTagList: the window is the caller's.
 *   - no LockPubScreen: an adopted window's screen is already locked by whoever
 *     opened the window. Locking it again here would need a matching unlock at
 *     teardown, and getting that count wrong outlives our process.
 * context->ExternalWindow is what tells vid_CloseWindow to skip both.
 */
static GLboolean vid_AdoptWindow(GLcontext context, struct Window *window, int w, int h)
{
	int ret;

	if (!context || !window)
		return GL_FALSE;

	/* FIRST, before anything can fail. Every failure below lands on the Duh
	 * label, which calls vid_CloseWindow -- and that must already know not to
	 * close the caller's window on the way out. */
	context->ExternalWindow = GL_TRUE;

	context->v3dWindow = window;
	context->v3dScreen = window->WScreen;

	context->v3dBitMap = AllocBitMap((ULONG)w, (ULONG)h, 32, BMF_MINPLANES|BMF_DISPLAYABLE,
		window->RPort->BitMap);
	if (!context->v3dBitMap) goto Duh;

	/* An RGBA32 screen's friend bitmap is R,G,B,A: store without the swap.
	 * Anything else keeps the B,G,R,A store it always had. */
	context->TargetRGBA = (vid_TargetOrder(context->v3dBitMap) == 1) ? GL_TRUE : GL_FALSE;

	context->v3dRastPort = malloc(sizeof(struct RastPort));
	if (!context->v3dRastPort)
	{
		E(("Error: unable to allocate rastport memory\n"));
		goto Duh;
	}

	InitRastPort(context->v3dRastPort);
	context->v3dRastPort->BitMap = context->v3dBitMap;

	ret = v3d_context_init(&context->backend, &context->device, (v3d_u16)w, (v3d_u16)h);
	if (ret != 0) goto Duh;

	/* Probe only, never held -- see vid_OpenWindow's own comment for the
	 * windowed-mode hang this shape exists to avoid. */
	{
		void *probe = LockBitMapTags(context->v3dBitMap,
			LBMI_BYTESPERROW, (ULONG)&context->bprow,
			LBMI_BASEADDRESS, (ULONG)&context->vmembase,
			TAG_DONE);
		if (!probe) goto Duh;
		UnLockBitMap(probe);
	}

	GLScissor(context, 0, 0, w, h);

	/* The caller's window serves for input too, same as real windowed mode.
	 * A host with its own event loop simply never calls MGLMainLoop. */
	context->inputWindow = context->v3dWindow;

	return GL_TRUE;

Duh:
	E(("Error: adopting the application's window failed\n"));
	vid_CloseWindow(context);
	return GL_FALSE;
}

/*
 * vid_AdoptWindow's sibling for a BITMAP the application owns
 * (MGLCreateContextFromBitMap). Shorter than either of the other
 * two, because it neither opens nor allocates anything: the caller's bitmap IS
 * the render target.
 *
 * v3dWindow stays NULL, deliberately -- there is no window here, and that is
 * exactly what MGLSwitchDisplay's ExternalBitMap check relies on to skip the
 * ClipBlit. The host presents; we only fill.
 */
static GLboolean vid_AdoptBitMap(GLcontext context, struct BitMap *bitmap, int w, int h)
{
	int ret;

	if (!context || !bitmap)
		return GL_FALSE;

	/* FIRST, so the Duh path below cannot free the caller's bitmap. */
	context->ExternalBitMap = GL_TRUE;

	context->v3dBitMap = bitmap;

	context->v3dRastPort = malloc(sizeof(struct RastPort));
	if (!context->v3dRastPort)
	{
		E(("Error: unable to allocate rastport memory\n"));
		goto Duh;
	}

	InitRastPort(context->v3dRastPort);
	context->v3dRastPort->BitMap = context->v3dBitMap;

	ret = v3d_context_init(&context->backend, &context->device, (v3d_u16)w, (v3d_u16)h);
	if (ret != 0) goto Duh;

	/* Probe only, never held -- see vid_OpenWindow's comment. This also proves
	 * the caller's bitmap is genuinely CGX-lockable before any rendering is
	 * attempted against it. */
	{
		void *probe = LockBitMapTags(context->v3dBitMap,
			LBMI_BYTESPERROW, (ULONG)&context->bprow,
			LBMI_BASEADDRESS, (ULONG)&context->vmembase,
			TAG_DONE);
		if (!probe)
		{
			E(("Error: the supplied bitmap could not be locked\n"));
			goto Duh;
		}
		UnLockBitMap(probe);

		/* FOUR BYTES PER PIXEL, checked HERE and by bytes-per-row -- NOT by
		 * depth.
		 *
		 * Depth is the wrong question: on CGX a truecolour bitmap reports
		 * depth 24, because the eighth byte is alpha and alpha is not depth.
		 * A GetBitMapAttr(BMA_DEPTH) == 32 test would reject perfectly good
		 * ARGB32 bitmaps -- including the driver's OWN AllocBitMap(...,32,...)
		 * surfaces.
		 *
		 * What actually matters is that V3D can write RGBA8 straight into this
		 * memory, i.e. four bytes per pixel. bprow comes from the lock we just
		 * did, so this costs nothing extra and tests the real requirement. A
		 * 16-bit bitmap gives bprow ~= width*2 and is refused; padding only
		 * makes bprow larger, never smaller, so the comparison is safe.
		 * (GetCyberMapAttr's CYBRMATTR_BPPIX would answer the same question
		 * with an extra call; bprow is already in hand from the lock above.) */
		if (context->bprow < (ULONG)w * 4)
		{
			E(("vid_AdoptBitMap: bprow %lu for width %ld -- needs 4 bytes/pixel\n",
			   (ULONG)context->bprow, (LONG)w));
			E(("Error: the supplied bitmap is not 32-bit (needs 4 bytes per pixel,\n"
			       "       got %lu bytes per row for a width of %d)\n",
			       (unsigned long)context->bprow, w));
			goto Duh;
		}

		/* AND IN THE BITMAP'S OWN ORDER WHERE THE STORE CAN WRITE IT. The
		 * colour store wrote B,G,R,A into every bitmap, so an R8G8B8A8 one came
		 * out with red and blue swapped; R,G,B,A is the same store without
		 * r_b_swap. The alpha-first layouts (A8R8G8B8, A8B8G8R8) have no store
		 * order here and keep the B,G,R,A they always got -- wrong colours, as
		 * before, but a context: refusing it would hand a program that never
		 * checked the result a NULL context, and a friend bitmap of the
		 * Workbench is alpha-first whenever the Workbench is. */
		{
			int order = vid_TargetOrder(context->v3dBitMap);

			if (order < 0)
				E(("Warning: the supplied bitmap is neither B8G8R8A8 nor R8G8B8A8; drawn as B8G8R8A8\n"));
			context->TargetRGBA = (order == 1) ? GL_TRUE : GL_FALSE;
		}
	}

	GLScissor(context, 0, 0, w, h);

	/* No window, so no input window either: a host that supplies a bare bitmap
	 * is running its own event loop by definition and never calls MGLMainLoop. */
	context->inputWindow = NULL;

	return GL_TRUE;

Duh:
	E(("Error: adopting the application's bitmap failed\n"));
	vid_CloseWindow(context);
	return GL_FALSE;
}

GLboolean MGLResizeContext(GLcontext context, GLsizei width, GLsizei height)
{
	/* Fullscreen only -- matches the original, which only ever resized
	 * the no-w3dBitMap (fullscreen) case. Like the original's
	 * vid_ReopenDisplay, the screen and the size-dependent render memory are
	 * rebuilt while the textures and all GL/render state survive: wait for
	 * the last render, drop any pass in progress (its command lists were
	 * built for the old size; the next draw starts a fresh one), then close
	 * and reopen keeping the backend. */
	if (!context->v3dBitMap)
	{
		extern void MGLFlushPendingRender(GLcontext context);

		/* A zero or negative size would reach OpenScreenTags as a nonsense
		 * mode request. GL 1.1 4.1 uses GL_INVALID_VALUE for this shape of
		 * argument, and the display is left exactly as it was. */
		if (width <= 0 || height <= 0)
		{
			GLFlagError(context, 1, GL_INVALID_VALUE);
			return GL_FALSE;
		}

		MGLFlushPendingRender(context);
		context->backend.frame_active = FALSE;
		vid_CloseDisplay(context, GL_TRUE);

		/* The reopen can fail -- the depth ladder runs out of modes, or the
		 * new size does not fit in Chip RAM. vid_OpenDisplay returns GLboolean,
		 * and discarding it would leave the display CLOSED while the call
		 * looked like it had worked: every later draw would go nowhere and the
		 * only symptom would be that the picture stopped.
		 *
		 * Reported by the return value rather than a GL error, because GL has
		 * no code that means "the display mode could not be reopened" --
		 * GL_OUT_OF_MEMORY would name a cause that is usually not the real
		 * one. The context keeps its textures and GL state either way
		 * (keep_backend), so a caller that retries at a size which does fit
		 * recovers. */
		if (!vid_OpenDisplay(context, (int)width, (int)height, GL_TRUE))
		{
			E(("MGLResizeContext: reopen at %ldx%ld FAILED -- display is closed\n",
			   (LONG)width, (LONG)height));
			return GL_FALSE;
		}

		/* The same two calls MGLCreateContext makes after a successful open,
		 * and for the same reason: the viewport and depth range belong to the
		 * drawable's size. Without them the old viewport survives, so after a
		 * shrink it describes an area larger than the drawable and after a
		 * grow it leaves the new edges unrendered. The CLEAR COLOUR is
		 * deliberately not reset -- that is the application's state, not the
		 * drawable's, and it has to survive a resize. */
		GLDepthRange(context, 0.0, 1.0);
		GLViewport(context, 0, 0, (GLsizei)width, (GLsizei)height);
		return GL_TRUE;
	}

	/* Windowed: the original only ever resized the fullscreen case, and a
	 * windowed context is sized by the window its host owns. Nothing was
	 * asked for and nothing failed. */
	return GL_TRUE;
}

/* Returns context->inputWindow, the same window MGLGetInputWindowHandle()
 * returns -- NOT context->v3dWindow, which is always NULL in fullscreen (see
 * vid_OpenDisplay's own comment for why), so a caller wanting a window to
 * read input from would get nothing there.
 *
 * This deliberately does NOT touch context->v3dWindow itself -- only this
 * function's return value differs from it. v3dWindow stays NULL in
 * fullscreen, because it is load-bearing as the windowed-vs-fullscreen mode
 * flag, not just a handle: GLViewport (viewport.c) branches on it for the
 * Y-flip origin, and MGLLockBack (this file) for whether a fullscreen
 * double-buffered context has a back-buffer address to hand out. Flipping
 * v3dWindow itself would silently break both. */
void *MGLGetWindowHandle(GLcontext context)
{
	return context->inputWindow;
}

void *MGLGetInputWindowHandle(GLcontext context)
{
	return context->inputWindow;
}

void mglChooseGuardBand(GLboolean flag)
{
	g_req.guardBand = flag;
}


void mglChooseVertexBufferSize(int size)
{
	g_req.vertexBufferSize = size;
}

/*
 * THE PER-VERTEX BUFFERS GROW WITH THE BLOCK. Every one of them -- the vertex
 * buffer, the normal buffer, the glArrayElement index and texcoord snapshots,
 * and draw.c's vertex-number table s_seq -- was sized once, at MGLInitContext,
 * to mglChooseVertexBufferSize's value (1024 by default), and a glBegin/glEnd
 * block longer than that lost every vertex past the limit with
 * GL_OUT_OF_MEMORY. GL has no such limit and clients do not expect one: a
 * 1,000-vertex mesh or a few hundred particles as one GL_QUADS block are
 * ordinary, and RadeonGL's and GLTron's demos stopped on it.
 *
 * Called by GLVertex4f, GLNormal3f (inside a block only) and GLArrayElement
 * when the block reaches the end: the size doubles, up to MGL_VB_GROW_MAX
 * (gl.h). Nothing outside the open block points into these buffers -- the
 * draws copy vertices into their own attribute memory at emit time, and a
 * display-list replay swaps its own batch in and back -- except the array
 * pointers MGLInitContext aims at VertexBuffer as placeholders (and
 * GLGetPointerv recognises by address), which are moved along. So moving them
 * mid-block is safe. All-or-nothing: on a failed allocation the old buffers
 * stay, s_seq included, and the caller reports GL_OUT_OF_MEMORY as before.
 * The grown size stays for the context's life. WBuffer is not grown: nothing
 * in the core reads it.
 */
GLboolean mgl_GrowVertexBuffer(GLcontext context)
{
	extern GLboolean d_AllocSeq(int size);
	GLuint     oldsize = context->VertexBufferSize;
	GLuint     newsize;
	MGLVertex *oldvb = context->VertexBuffer;
	MGLVertex *vb;
	MGLNormal *nb;
	GLfloat   *ts, *tt;
	GLuint    *ei;

	if (oldsize >= MGL_VB_GROW_MAX)
		return GL_FALSE;
	newsize = oldsize * 2;
	if (newsize < 256)
		newsize = 256;
	if (newsize > MGL_VB_GROW_MAX)
		newsize = MGL_VB_GROW_MAX;

	vb = malloc(sizeof(MGLVertex) * newsize);
	nb = malloc(sizeof(MGLNormal) * newsize);
	ei = malloc(sizeof(GLuint) * newsize);
	ts = malloc(sizeof(GLfloat) * newsize);
	tt = malloc(sizeof(GLfloat) * newsize);
	/* d_AllocSeq allocates the new table before it frees the old one, so a
	 * failure leaves the old table in place. */
	if (!vb || !nb || !ei || !ts || !tt || !d_AllocSeq((int)newsize))
		goto fail;

	memcpy(vb, context->VertexBuffer, sizeof(MGLVertex) * oldsize);
	memcpy(nb, context->NormalBuffer, sizeof(MGLNormal) * oldsize);
	memcpy(ei, context->ElementIndex, sizeof(GLuint) * oldsize);
	memcpy(ts, context->ElementTexS, sizeof(GLfloat) * oldsize);
	memcpy(tt, context->ElementTexT, sizeof(GLfloat) * oldsize);

	/* The placeholders MGLInitContext set for arrays the application has not
	 * pointed anywhere yet follow the buffer, or glGetPointerv would answer a
	 * freed address instead of NULL and a draw would read freed memory. */
	if (context->ArrayPointer.verts == (UBYTE *)&oldvb->v.x)
		context->ArrayPointer.verts = (UBYTE *)&vb->v.x;
	if (context->ArrayPointer.colors == (UBYTE *)&oldvb->color)
		context->ArrayPointer.colors = (UBYTE *)&vb->color;
	if (context->ArrayPointer.texcoords == (UBYTE *)&oldvb->v.u0)
		context->ArrayPointer.texcoords = (UBYTE *)&vb->v.u0;

	free(context->VertexBuffer);
	free(context->NormalBuffer);
	free(context->ElementIndex);
	free(context->ElementTexS);
	free(context->ElementTexT);

	context->VertexBuffer     = vb;
	context->NormalBuffer     = nb;
	context->ElementIndex     = ei;
	context->ElementTexS      = ts;
	context->ElementTexT      = tt;
	context->VertexBufferSize = newsize;
	D(("mgl_GrowVertexBuffer: %ld -> %ld vertices\n", (LONG)oldsize, (LONG)newsize));
	return GL_TRUE;

fail:
	if (vb) free(vb);
	if (nb) free(nb);
	if (ei) free(ei);
	if (ts) free(ts);
	if (tt) free(tt);
	return GL_FALSE;
}

void mglChooseMtexBufferSize(int size)
{
	int align = size % 4; /* bufferindex is 1/4 size */

	g_req.mtBufferSize = size;

	if(align)
	{
	  	g_req.mtBufferSize += 4-align;
	}
}

/* A size outside 1..MGL_MAX_TEXTURE_NAMES is ignored and the current value
 * kept, which is mglChooseZBufferDepth's arrangement further down: checked
 * here, checked again where the tables are allocated. There is no context yet
 * when this is called, so glGetError has nowhere to record and the serial line
 * is the only channel. A stored 0 would let glGenTextures hand out name 1
 * and write past a zero-length table. */
void mglChooseTextureBufferSize(int size)
{
	if (size < 1 || size > MGL_MAX_TEXTURE_NAMES)
	{
		E(("mglChooseTextureBufferSize: %ld outside 1..%ld, keeping %ld\n",
			(LONG)size, (LONG)MGL_MAX_TEXTURE_NAMES,
			(LONG)g_req.textureBufferSize));
		return;
	}

	g_req.textureBufferSize = size;
}

void mglChooseNumberOfBuffers(int number)
{
	/* Takes effect at the next MGLCreateContext/MGLResizeContext -- see the
	 * g_req.numberOfBuffers declaration comment above. Fullscreen only. */
	g_req.numberOfBuffers = number;
}

void mglChoosePixelDepth(int depth)
{
	g_req.pixelDepth = depth;
}

/* Z-BUFFER precision, in bits: 32 = D32F (default), 16 = D16.
 *
 * Note the neighbour directly above: mglChoosePixelDepth sets the SCREEN's
 * bits-per-pixel. This one has nothing to do with that. "Depth" means screen
 * depth almost everywhere on AmigaOS (SA_Depth, CYBRMATTR_DEPTH, and this very
 * file's own vid_OpenDisplay code), and requesting SA_Depth=32 against a
 * 24-bit mode can make OpenScreenTags fail with OSERR_TOODEEP (see
 * g_req.pixelDepth's own declaration comment) -- hence "ZBuffer" in the name
 * rather than a bare "Depth".
 *
 * Must be called BEFORE MGLCreateContext, like the rest of the mglChoose*
 * family: the Z buffer is allocated during context init and sized from this,
 * so it cannot change while a context lives. Calling it afterwards affects
 * only the NEXT context.
 *
 * Anything other than 16 is treated as 32, validated again in v3d_context_init
 * -- a bogus value must never yield an undersized Z buffer, since that would
 * be a GPU write past the allocation rather than a visual glitch.
 *
 * D16 is a genuine downgrade in depth precision, offered only for callers who
 * want the memory back. */
void mglChooseZBufferDepth(int bits)
{
	extern int g_v3d_requested_zbuffer_bits;

	g_v3d_requested_zbuffer_bits = (bits == 16) ? 16 : 32;
}

void mglProposeCloseDesktop(GLboolean closeme)
{
	g_req.closeWorkbench = closeme;
}

/* MGLInit calls this, so every program starts from the documented default.
 * Capturing the flag into the context fixes a change made DURING a context's
 * life, but not the carry-over: the request is a library-wide static and the
 * library is resident, so one program's GL_TRUE would still be read when the
 * next program's display opens. Reset at MGLInit rather than at context
 * teardown, because a program that sets the flag and then never creates a
 * context would otherwise still leave it set. */
void vid_ResetCloseDesktopRequest(void)
{
	g_req.closeWorkbench = GL_FALSE;
}

void mglProhibitMipMapping(GLboolean flag)
{
	g_req.noMipMapping = flag;
}

void mglProhibitAlphaFallback(GLboolean flag)
{
	g_req.noFallbackAlpha = flag;
}

void mglChooseWindowMode(GLboolean flag)
{
	g_req.windowMode = flag;
}


/*
 * GLclampf means what the name says: GL clamps these components to [0,1] at
 * specification time, and this did not.
 *
 * Without the clamp a negative component is scaled to a negative float and then
 * cast to GLubyte, which wraps rather than saturating -- so a component crossing
 * zero jumps from 0 to near 255 instead of staying at black. An application
 * fading a sky past black by subtracting a growing value from each component
 * showed this as the WHOLE sky stepping blue -> red -> yellow -> white -> grey,
 * as red, then green, then blue went negative in turn and wrapped high.
 *
 * Only the clamp is added. In-range values keep exactly the conversion they had,
 * so nothing that was already correct moves, and deliberately no rounding term
 * is introduced -- on this target a float-to-integer cast rounds under the
 * caller's FPCR, and adding 0.5 first makes every exact integer a tie.
 */
static GLclampf ctx_ClampUnit(GLclampf v)
{
	if (v < 0.0f) return 0.0f;
	if (v > 1.0f) return 1.0f;
	return v;
}

void GLClearColor(GLcontext context, GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha)
{
	red   = ctx_ClampUnit(red);
	green = ctx_ClampUnit(green);
	blue  = ctx_ClampUnit(blue);
	alpha = ctx_ClampUnit(alpha);

	red *= 255.0;
	green *= 255.0;
	blue *= 255.0;
	alpha *= 255.0;

	context->ClearColor = ((GLubyte)(alpha)<<24)
						+ ((GLubyte)(red)<<16)
						+ ((GLubyte)(green)<<8)
						+ ((GLubyte)(blue));
}

void GLDepthMask(GLcontext context, GLboolean flag)
{
	/* No immediate hardware call -- see this file's header comment. */
	context->DepthMask = flag;
}

/*
 * Recompute the early-Z direction implied by the current depth state. Called
 * only from GLDepthFunc and MGLSetState(GL_DEPTH_TEST) -- the two places that
 * can change it -- so the per-draw early-Z accumulation in draw.c does not
 * have to derive it on every draw call; see depth_ez_dir's comment
 * (v3d_context.h).
 *
 * Mapping is MESA's, from v3dx_state.c: LESS/LEQUAL pick "nearer wins",
 * GREATER/GEQUAL pick "farther wins", NEVER/EQUAL are compatible with either
 * so they cost the frame nothing, and ALWAYS/NOTEQUAL cannot be expressed as
 * a direction at all. Depth test disabled contributes no opinion, matching
 * MESA leaving ez_state UNDECIDED when depth_enabled is false.
 */
static void v3d_update_depth_ez_dir(GLcontext context)
{
	V3DContext* backend = &context->backend;

	if (context->DepthTest_State != GL_TRUE)
	{
		backend->depth_ez_dir = V3D_EZ_UNDECIDED;
		return;
	}

	switch (backend->zmode)
	{
		case V3D_Z_LESS:
		case V3D_Z_LEQUAL:   backend->depth_ez_dir = V3D_EZ_LT_LE; break;
		case V3D_Z_GREATER:
		case V3D_Z_GEQUAL:   backend->depth_ez_dir = V3D_EZ_GT_GE; break;
		case V3D_Z_NEVER:
		case V3D_Z_EQUAL:    backend->depth_ez_dir = V3D_EZ_UNDECIDED; break;
		/* ALWAYS/NOTEQUAL -- this is the arm a scissored depth clear lands
		 * in, which is why no hand-set early-Z flag is needed for it. */
		default:             backend->depth_ez_dir = V3D_EZ_DISABLED; break;
	}
}

void GLDepthFunc(GLcontext context, GLenum func)
{
	v3d_u32 zmode = V3D_Z_LESS;

	switch(func)
	{
		case GL_NEVER:      zmode = V3D_Z_NEVER; break;
		case GL_LESS:       zmode = V3D_Z_LESS; break;
		case GL_EQUAL:      zmode = V3D_Z_EQUAL; break;
		case GL_LEQUAL:     zmode = V3D_Z_LEQUAL; break;
		case GL_GREATER:    zmode = V3D_Z_GREATER; break;
		case GL_NOTEQUAL:   zmode = V3D_Z_NOTEQUAL; break;
		case GL_GEQUAL:     zmode = V3D_Z_GEQUAL; break;
		case GL_ALWAYS:     zmode = V3D_Z_ALWAYS; break;
		default:
			/* Refused, not applied: returning here leaves the current depth
			 * function unchanged instead of falling through to the
			 * assignment below, which would switch the test to LESS. */
			GLFlagError(context, 1, GL_INVALID_ENUM);
			return;
	}
	context->backend.zmode = zmode;
	v3d_update_depth_ez_dir(context);
}


void GLClearDepth(GLcontext context, GLclampd depth)
{
	context->ClearDepth = (double)depth;
}

/*
 * Frame accumulation. V3D bins across a whole frame and then renders once;
 * there is no per-call immediate-mode rasterization the way Warp3D had, so
 * a frame is built in two pieces:
 *
 *  - gl_FrameBegin: emits just the BINNING PREAMBLE, and returns without
 *    doing anything when a frame is already active (apart from the
 *    render-pass split it handles; see its own comment). Cross-checked
 *    against MESA's real v3d driver (v3dx_draw.c's v3dX(start_binning),
 *    v3dx_job.c's bcl_epilogue's FLUSH) for exactly what job startup emits
 *    -- TILE_BINNING_MODE_CFG, FLUSH_VCD_CACHE, OCCLUSION_QUERY_COUNTER,
 *    START_TILE_BINNING, and nothing else (draw.c's own terminal functions
 *    emit the actual per-draw-call state and VertexArrayPrims/
 *    IndexedPrimList in between this and the eventual FLUSH). GLClear calls
 *    this to guarantee a frame exists and then records what it wants
 *    cleared; draw.c's terminal functions call it too, for the same reason.
 *  - gl_FramePresent (further down this file): the "flush and submit" step,
 *    called from MGLSwitchDisplay -- finalizes binning (FLUSH), builds the
 *    INDIRECT+RENDER lists (consuming the recorded clear values plus
 *    whatever draw calls have appended to the binning list since
 *    gl_FrameBegin), submits both, waits for the binning, and clears
 *    frame_active.
 *
 * gl_FrameBegin is not static: draw.c needs to call it too, declared there
 * via a plain extern (matching this project's existing convention for
 * cross-file GL-layer helpers, e.g. fog_Set).
 */
/*
 * MGLFlushPendingRender is separate from gl_FrameBegin, and public, because
 * of the deferred wait below: gl_FramePresent acquires the bitmap lock and
 * does not release it, so the lock outlives the frame and is released only
 * by the next call to this function. That is fine for a plain render loop
 * (nothing runs between one frame's gl_FramePresent and the next frame's
 * gl_FrameBegin except more GL calls), but a host loop that polls Intuition
 * messages between frames -- MGLMainLoop (others.c) calls GetMsg(), a real
 * exec.library call -- would do so while the lock is still held, violating
 * cybergraphics.library's rule against any library call while a bitmap is
 * locked (see vid_OpenDisplay's own comment for the citation). Calling this
 * first guarantees no lock is outstanding across such a call.
 */
/* Set by MGLFlushPendingRender below whenever the deferred render wait
 * fails (error or timeout) -- 0=success (default), 1=error_detected,
 * 2=timed_out, matching v3d_wait_result's own values. Exposed as a
 * plain int (not the enum) so consumers don't need to include this
 * backend's own headers just to read it. Sticky: never reset back to
 * 0 once set, since a real stall at this specific wait never recovers
 * on its own -- a host application should check this after every frame
 * and exit cleanly rather than soft-lock forever retrying the same
 * permanently-failed wait. */
int g_mglv3d_last_render_wait_result = 0;

/* Set TRUE when gl_FramePresent drops a frame_corrupted frame, cleared
 * (after logging) at the very next frame that actually reaches a real
 * v3d_submit_render -- lets that one log line show exactly what state
 * the reused build_slot/state_buf is in for the first real submit after
 * a drop, without flooding the log on every ordinary frame. */
static GLboolean s_mglv3d_frame_dropped_pending_compare = GL_FALSE;

/* Window mode only: mglSwitchDisplay's ClipBlit copies the window's
 * off-screen render target on the CPU right after the GPU wrote it. The exec
 * rule for a device writing memory: CachePreDMA before the write,
 * CachePostDMA after it -- without them the ClipBlit can copy stale 64-byte
 * CPU cache lines of the previous frame. gl_FramePresent does the Pre just before
 * submitting a window render and records the range here; MGLFlushPendingRender
 * does the Post after that render's wait, while the bitmap is still locked,
 * before the ClipBlit. Fullscreen never sets it: nothing on the CPU reads the
 * screen.
 *
 * OPT-IN, OFF BY DEFAULT: build with -DMGLV3D_WINDOW_CACHE_PAIR=1 to enable
 * it. The pair covers the whole window bitmap every frame, which costs real
 * frame rate. With the switch at 0 the Pre is never done, so s_window_dma_len
 * stays 0 and the Post never runs either. glReadPixels' own pair (MGLReadbackBegin) is separate and always
 * on. */
#ifndef MGLV3D_WINDOW_CACHE_PAIR
#define MGLV3D_WINDOW_CACHE_PAIR 0
#endif
static APTR  s_window_dma_addr = NULL;
static ULONG s_window_dma_len  = 0;

/* ===================== FRAME SUBMISSION TASK =====================
 *
 * CyberGraphX states three rules for a bitmap lock: hold it a short time,
 * never longer than one frame, and make no library call inside it --
 * LBMI_BASEADDRESS is "ONLY VALID INSIDE OF THE LOCK/UNLOCKBITMAP CALL"
 * (cybergraphics.doc/LockBitMapTagList). While one is held every other display
 * user -- Intuition's pointer, console.device -- waits for it, so an unbounded
 * hold takes the whole machine: no Guru, no way back to Workbench.
 *
 * THE LOCK IS TAKEN ON THE APPLICATION'S TASK, in gl_FramePresent, and that is
 * load-bearing: a lock held by a DIFFERENT task blocks this task's own library
 * calls -- a screen-RastPort overlay, an Intuition call, a console write -- for
 * as long as it is held, which measures a 3x frame-rate loss on a demo that
 * draws an overlay right after presenting. Both submits stay here too, so the
 * task is never between the application and the GPU. Binning's wait in
 * particular: moved to a second task at the same priority it time-slices
 * against the work the frame-pipelining overlap exists to allow, ~10% fps.
 *
 * THE TASK RELEASES, and that is its whole job. It polls BFC/RFC off a
 * timer.device tick, ONE register read per wake, and unlocks the instant the
 * render is done. There is no V3D interrupt on the Amiga side -- this driver
 * polls where the kernel takes an IRQ -- so a timed poll is the only way to
 * notice completion without spinning. MGLFlushPendingRender releases as well,
 * on the application's task, and MGLSubmitterRelease claims the handle under
 * Forbid so whichever reaches it first unlocks exactly once.
 *
 * At speed the application wins that race every frame: its next GL call lands
 * well inside one tick. So the tick matters only for an application that STOPS
 * calling GL, and a stranded lock is impossible either way -- every drop path
 * leaves the handle claimable rather than owned.
 *
 * MGLSUBMIT_TICK_US bounds how long the lock LINGERS past the render for such
 * an application, not how long anything waits for it. Wakeups per frame are
 * 1 + render/tick, the tick re-arming only while the render runs, so a LONG
 * interval is the cheap one and nothing on the fast path ever reaches it.
 *
 * The render CL carries the framebuffer address, filled from
 * context->vmembase/bprow as last confirmed under a lock.
 * mgl_AcquireRenderLock re-reads both inside the new lock and drops the frame
 * if either moved, so the GPU is never pointed at an address the bitmap has
 * left.
 *
 * Why a bare Task is enough: the submits are memory-mapped bridge accesses
 * needing no library base, the lock uses CyberGfxBase which is a library
 * global (built with neither -fbaserel nor -resident, so globals need no
 * per-task base register), and kprintf is RawDoFmt with SysBase read from
 * location 4. Nothing on the path wants a Process or per-task CRT state.
 */

#define MGLSUBMIT_STACK   16384
#define MGLSUBMIT_TICK_US 4000

enum { MGLSUB_COLLECT = 0, MGLSUB_STOP };

struct MGLSubmitter
{
	struct Task *       task;
	APTR                stack;
	struct Task *       owner;      /* posts requests, waits for replies */
	struct MsgPort *    cmdPort;    /* on the task's stack; valid once started */
	struct MsgPort      replyPort;
	struct Message      msg;        /* ONE request in flight, never two */
	GLcontext           context;
	volatile GLboolean  started;
	volatile int        phase;
	BYTE                replySig;
	BYTE                readySig;
	BYTE                deathSig;
	BYTE                pollSig;    /* task's own; raised by the owner */

	/* Request: written by the owner before PutMsg, read by the task after. */
	struct BitMap *     bm;
	v3d_address         rndStart, rndEnd;
	ULONG               wantVmembase;
	ULONG               wantBprow;

	/* In flight between LOCK and the release. lastFrame and polling are
	 * written by the owner after it submits, read by the task on its tick. */
	APTR                lock;
	volatile v3d_u8     lastFrame;
	volatile GLboolean  polling;
	GLboolean           armed;
	v3d_wait_result     result;

	struct MsgPort *    timerPort;
	struct timerequest *timerIO;
};

static void MGLSubmitterArm(struct MGLSubmitter *s)
{
	if (!s->timerIO || s->armed)
		return;
	s->timerIO->tr_node.io_Command = TR_ADDREQUEST;
	s->timerIO->tr_time.tv_secs    = 0;
	s->timerIO->tr_time.tv_micro   = MGLSUBMIT_TICK_US;
	SendIO((struct IORequest *)s->timerIO);
	s->armed = GL_TRUE;
}

static void MGLSubmitterDisarm(struct MGLSubmitter *s)
{
	if (!s->timerIO || !s->armed)
		return;
	AbortIO((struct IORequest *)s->timerIO);
	WaitIO((struct IORequest *)s->timerIO);
	while (GetMsg(s->timerPort) != NULL)
		;
	s->armed = GL_FALSE;
}

/* The render is over (or has failed): let the display go. Called from BOTH
 * tasks -- the application at its next GL call, the submitter off its tick --
 * so the handle is claimed under Forbid and whoever gets it unlocks it once.
 * Neither caller is an interrupt, so Forbid is the right exclusion here. */
static void MGLSubmitterRelease(struct MGLSubmitter *s, v3d_wait_result wr)
{
	APTR lock;

	Forbid();
	lock       = s->lock;
	s->lock    = NULL;
	s->polling = GL_FALSE;
	Permit();

	if (!lock)
		return;             /* the other side got there first; its result stands */

	if (s_window_dma_len)
	{
		/* The Post for a window render's Pre (see s_window_dma_addr): after
		 * the write, still inside the lock. */
		ULONG len = s_window_dma_len;
		CachePostDMA(s_window_dma_addr, &len, 0);
		s_window_dma_len = 0;
	}

	UnLockBitMap(lock);
	s->result = wr;

	if (wr != v3d_wait_result_success)
	{
		E(("MGLSubmitter: render wait FAILED, result=%ld (0=success,1=error,2=timeout)\n",
		   (LONG)wr));
		/* Sticky, for a host that would rather exit than soft-lock -- see
		 * g_mglv3d_last_render_wait_result's own comment above. */
		g_mglv3d_last_render_wait_result = (int)wr;
	}
}

/* Lock the render target and confirm it has not moved. Runs on the
 * APPLICATION's task, which is the whole point: a lock held by another task
 * blocks every library call this task makes before its next GL call. The
 * submitter task only ever releases. */
static GLboolean mgl_AcquireRenderLock(struct MGLSubmitter *s)
{
	GLcontext context = s->context;
	ULONG     base    = 0;
	ULONG     bprow   = 0;

	s->result = v3d_wait_result_success;

	s->lock = LockBitMapTags(s->bm,
		LBMI_BYTESPERROW, (ULONG)&bprow,
		LBMI_BASEADDRESS, (ULONG)&base,
		TAG_DONE);
	if (!s->lock)
	{
		E_FEW(("MGLSubmitter: LockBitMapTags failed -- frame dropped\n"));
		g_mglv3d_frames_dropped++;
		s->result = v3d_wait_result_error_detected;
		return GL_FALSE;
	}

	if (base != s->wantVmembase || bprow != s->wantBprow)
	{
		/* The render CL already holds the old pair. Keep the new one for the
		 * next frame to build from and drop this frame, rather than let the
		 * GPU write where the bitmap no longer is. */
		E_FEW(("MGLSubmitter: render target moved (%lx/%lu -> %lx/%lu) -- frame dropped\n",
		   (ULONG)s->wantVmembase, (ULONG)s->wantBprow, base, bprow));
		context->vmembase = base;
		context->bprow    = bprow;
		if (context->NumBuffers >= 2)
		{
			/* s->bm is Buffers[BufNr]'s bitmap, so this is that entry. */
			context->BufVmembase[context->BufNr] = base;
			context->BufBprow[context->BufNr]    = bprow;
		}
		UnLockBitMap(s->lock);
		s->lock = NULL;
		g_mglv3d_frames_dropped++;
		s->result = v3d_wait_result_error_detected;
		return GL_FALSE;
	}

	return GL_TRUE;
}

/* Teardown only: MGLSubmitterStop must never leave the display locked, whatever
 * state the frame was in. The per-frame collect is the application's own, in
 * MGLFlushPendingRender -- it holds the lock, so it needs no message. */
static void MGLSubmitterCollect(struct MGLSubmitter *s)
{
	if (!s->lock)
		return;             /* already released; result stands */

	if (!s->polling)
	{
		/* Locked with nothing submitted behind it: release without waiting on
		 * a frame counter that was never set. */
		MGLSubmitterRelease(s, v3d_wait_result_success);
		return;
	}

	MGLSubmitterRelease(s, v3d_wait_render_timeout(s->lastFrame));
}

/* One register read, off the tick. */
static void MGLSubmitterTick(struct MGLSubmitter *s)
{
	int r;

	/* polling is FALSE between the LOCK reply and the owner's submit: the
	 * lock is held but no render is behind it yet, so there is nothing to
	 * poll and releasing would hand the bitmap back mid-handover. */
	if (!s->lock || !s->polling)
		return;

	r = v3d_poll_render(s->lastFrame);
	if (r == 0)
	{
		MGLSubmitterArm(s);
		return;
	}
	MGLSubmitterRelease(s, (r == 1) ? v3d_wait_result_success
	                                : v3d_wait_result_error_detected);
}

static void MGLSubmitterEntry(void)
{
	struct Task *        me = FindTask(NULL);
	struct MGLSubmitter *s  = (struct MGLSubmitter *)me->tc_UserData;
	struct MsgPort       port;
	struct Task *        owner;
	ULONG                death;
	ULONG                timerMask = 0;
	ULONG                pollMask  = 0;
	BYTE                 sig;

	sig = AllocSignal(-1);
	if (sig != -1)
	{
		port.mp_Node.ln_Name = NULL;
		port.mp_Node.ln_Pri  = 0;
		port.mp_Node.ln_Type = NT_MSGPORT;
		port.mp_Flags        = PA_SIGNAL;
		port.mp_SigBit       = sig;
		port.mp_SigTask      = me;
		NewList(&port.mp_MsgList);

		/* Both belong to this task: CreateMsgPort allocates the signal for
		 * whoever calls it. Without the timer the lock is simply held until
		 * the application asks, which is the old behaviour, so a failure here
		 * is worth a line but not worth refusing to run. */
		s->timerPort = CreateMsgPort();
		if (s->timerPort)
			s->timerIO = (struct timerequest *)CreateIORequest(s->timerPort,
			                                  sizeof(struct timerequest));
		if (s->timerIO && OpenDevice((STRPTR)"timer.device", UNIT_MICROHZ,
		                             (struct IORequest *)s->timerIO, 0) != 0)
		{
			DeleteIORequest((APTR)s->timerIO);
			s->timerIO = NULL;
		}
		if (!s->timerIO)
			E(("MGLSubmitter: no timer.device -- the bitmap lock will be held until the application asks\n"));
		else
			timerMask = 1L << s->timerPort->mp_SigBit;

		/* The owner raises this after it submits a render, so the task starts
		 * polling without a message and without blocking the owner. */
		s->pollSig = AllocSignal(-1);
		if (s->pollSig == -1)
			E(("MGLSubmitter: no poll signal -- the lock waits for the application\n"));
		else
			pollMask = 1L << s->pollSig;

		s->cmdPort = &port;      /* before started, which the owner waits on */
		s->started = GL_TRUE;
		Signal(s->owner, 1L << s->readySig);

		for (;;)
		{
			struct Message *m;
			ULONG           sigs = Wait((1L << sig) | timerMask | pollMask);

			if (timerMask && (sigs & timerMask))
			{
				while (GetMsg(s->timerPort) != NULL)
					;
				s->armed = GL_FALSE;
				MGLSubmitterTick(s);
			}

			/* A render has just been submitted: poll it once now, in case it
			 * is already done, and arm the tick if it is not. */
			if (pollMask && (sigs & pollMask))
				MGLSubmitterTick(s);

			while ((m = GetMsg(&port)) != NULL)
			{
				/* COLLECT and STOP both mean the same thing now: leave
				 * nothing locked. */
				MGLSubmitterCollect(s);
				ReplyMsg(m);
			}

			if (s->phase == MGLSUB_STOP)
				break;
		}

		MGLSubmitterDisarm(s);
		if (s->timerIO)
		{
			CloseDevice((struct IORequest *)s->timerIO);
			DeleteIORequest((APTR)s->timerIO);
		}
		if (s->timerPort)
			DeleteMsgPort(s->timerPort);
	}
	else
	{
		/* No signal left in this task, so there is nothing to build a port
		 * on. The owner sees cmdPort NULL and retires us. */
		E(("MGLSubmitterEntry: AllocSignal failed -- submit task giving up\n"));
		s->started = GL_TRUE;    /* cmdPort stays NULL: the owner gives up */
		Signal(s->owner, 1L << s->readySig);
	}

	/* The owner frees this struct the moment the death signal arrives, so both
	 * fields are read BEFORE the signal and nothing is touched after it.
	 * Forbid keeps this task from being switched out in between, so RemTask is
	 * reached with certainty. */
	owner = s->owner;
	death = 1L << s->deathSig;
	Forbid();
	Signal(owner, death);
	RemTask(NULL);
}

static void MGLSubmitterStop(GLcontext context);

/* Created on the first present rather than at display open, so every context
 * shape -- fullscreen, windowed, adopted window, adopted bitmap -- gets one
 * from the same place. The owner is whichever task presents first. */
static GLboolean MGLSubmitterStart(GLcontext context)
{
	struct MGLSubmitter *s;

	if (context->submitter)
	{
		if (context->submitter->cmdPort)
			return GL_TRUE;

		/* Created but gave up before publishing its port, which only
		 * MGLSubmitterEntry's AllocSignal failure does. Nothing clears a
		 * submitter in that state, so every later frame is refused -- hence
		 * the report, which is the only sign the caller gets. */
		E_FEW(("MGLSubmitterStart: submit task has no command port\n"));
		return GL_FALSE;
	}

	s = (struct MGLSubmitter *)AllocVec(sizeof(struct MGLSubmitter),
	                                    MEMF_PUBLIC | MEMF_CLEAR);
	if (!s)
		return GL_FALSE;

	s->replySig = -1;
	s->readySig = -1;
	s->deathSig = -1;
	s->pollSig  = -1;
	s->context  = context;
	s->owner    = FindTask(NULL);
	s->stack    = AllocVec(MGLSUBMIT_STACK, MEMF_PUBLIC | MEMF_CLEAR);
	s->task     = (struct Task *)AllocVec(sizeof(struct Task),
	                                      MEMF_PUBLIC | MEMF_CLEAR);
	s->replySig = AllocSignal(-1);
	s->readySig = AllocSignal(-1);
	s->deathSig = AllocSignal(-1);

	if (!s->stack || !s->task ||
	    s->replySig == -1 || s->readySig == -1 || s->deathSig == -1)
	{
		E(("MGLSubmitterStart: out of memory or signals\n"));
		if (s->replySig != -1) FreeSignal(s->replySig);
		if (s->readySig != -1) FreeSignal(s->readySig);
		if (s->deathSig != -1) FreeSignal(s->deathSig);
		if (s->task)  FreeVec(s->task);
		if (s->stack) FreeVec(s->stack);
		FreeVec(s);
		return GL_FALSE;
	}

	s->replyPort.mp_Node.ln_Type = NT_MSGPORT;
	s->replyPort.mp_Flags        = PA_SIGNAL;
	s->replyPort.mp_SigBit       = s->replySig;
	s->replyPort.mp_SigTask      = s->owner;
	NewList(&s->replyPort.mp_MsgList);

	s->msg.mn_Node.ln_Type = NT_MESSAGE;
	s->msg.mn_ReplyPort    = &s->replyPort;
	s->msg.mn_Length       = sizeof(s->msg);

	/* The owner's priority. Nothing here busy-polls while the application has
	 * work to do: the tick costs one register read, and the only busy wait
	 * runs with the owner blocked on its reply. */
	s->task->tc_Node.ln_Type = NT_TASK;
	s->task->tc_Node.ln_Pri  = s->owner->tc_Node.ln_Pri;
	s->task->tc_Node.ln_Name = "MiniGL submit";
	s->task->tc_SPLower      = s->stack;
	s->task->tc_SPUpper      = (APTR)((ULONG)s->stack + MGLSUBMIT_STACK);
	s->task->tc_SPReg        = s->task->tc_SPUpper;
	s->task->tc_UserData     = (APTR)s;

	context->submitter = s;

	if (!AddTask(s->task, (APTR)MGLSubmitterEntry, NULL))
	{
		E(("MGLSubmitterStart: AddTask failed\n"));
		context->submitter = NULL;
		FreeSignal(s->replySig);
		FreeSignal(s->readySig);
		FreeSignal(s->deathSig);
		FreeVec(s->task);
		FreeVec(s->stack);
		FreeVec(s);
		return GL_FALSE;
	}

	/* The task signals once cmdPort is published, or once it has given up. */
	Wait(1L << s->readySig);

	if (!s->cmdPort)
	{
		MGLSubmitterStop(context);
		return GL_FALSE;
	}

	D(("MGLSubmitterStart: submit task running at pri %ld, timer %s\n",
	   (LONG)s->task->tc_Node.ln_Pri, s->timerIO ? "armed" : "UNAVAILABLE"));
	return GL_TRUE;
}

/* TRUE when the calling task may collect and stop the submitter: there is
 * none, or the caller is its owner, whose signals its reply port and death
 * signal are. */
static GLboolean MGLSubmitterIsCallers(GLcontext context)
{
	struct MGLSubmitter *s = context->submitter;

	return (GLboolean)(s == NULL || s->owner == FindTask(NULL));
}

/* Callers must have collected any outstanding reply first: there is one
 * message, so a request in flight would consume the stop reply. */
static void MGLSubmitterStop(GLcontext context)
{
	struct MGLSubmitter *s = context->submitter;

	if (!s)
		return;

	if (s->cmdPort)
	{
		s->phase = MGLSUB_STOP;
		PutMsg(s->cmdPort, &s->msg);
		WaitPort(&s->replyPort);
		(void)GetMsg(&s->replyPort);
		/* Sent when the task will never touch s again. */
		Wait(1L << s->deathSig);
	}

	FreeSignal(s->replySig);
	FreeSignal(s->readySig);
	FreeSignal(s->deathSig);
	FreeVec(s->task);
	FreeVec(s->stack);
	FreeVec(s);
	context->submitter = NULL;
}

void MGLFlushPendingRender(GLcontext context)
{
	V3DContext* backend = &context->backend;

	/* Frame pipelining: gl_FrameBegin calls this before it resets/reuses
	 * build_slot's 4 CL buffers for a new frame -- and if the LAST frame that
	 * used this slot submitted its render without waiting for it (see
	 * gl_FramePresent's own comment on v3d_submit_render), that is the one
	 * point where the CPU is about to start overwriting bytes the GPU might
	 * still be reading. Wait
	 * (bounded, same timeout/OOM handling as every other wait in this
	 * codebase) for it to actually finish before touching this slot. While no
	 * render is outstanding, this whole function is a no-op.
	 *
	 * render_pending is a SINGLE flag, not per-CL-slot -- there's only one
	 * framebuffer and therefore only one lock ever outstanding, independent
	 * of which CL-buffer slot is active. See its own comment
	 * (v3d_context.h). */
	if (backend->render_pending && context->submitter)
	{
		struct MGLSubmitter *s = context->submitter;
		v3d_wait_result wr;

		/* Usually nothing to do: the submitter's tick has already polled the
		 * render done and released, and its result stands. Otherwise finish it
		 * here -- a busy wait costs nothing, this task would be waiting for
		 * the render either way before it may reuse the CL buffers. */
		if (s->polling)
		{
			MGLSubmitterRelease(s, v3d_wait_render_timeout(s->lastFrame));
#ifdef MGLV3D_FRAMEPROF
			/* This call is the one that costs frame time -- the submitter's
			 * own collect runs on its task, off this path. */
			g_fp_rwait_calls++;
			g_fp_rwait_iters += g_mglv3d_render_wait_iterations;
#endif
		}
		wr = s->result;

		backend->render_pending = FALSE;

		/* The stamp just waited for is the newest submitted and the count is
		 * monotonic, so no buffer's render is outstanding any more. */
		context->BufRenderPending[0] = GL_FALSE;
		context->BufRenderPending[1] = GL_FALSE;
		context->BufRenderPending[2] = GL_FALSE;

		/* TEXTURE RENAMING: this reply is the one instant at which the GPU
		 * is provably finished with a submitted command list, so it is the
		 * only place parked texture memory may be released. A texture renamed
		 * mid-frame N is named by the CL submitted at the END of frame N, and
		 * that CL is retired by the wait the task just completed -- which
		 * gl_FrameBegin collects here for frame N+1. See v3d_texture_rename
		 * (backend/hw/v3d_texture.c) for the mechanism.
		 *
		 * The task has already released the bitmap by now, and the drain
		 * calls FreeVec -- which must not happen under that lock.
		 *
		 * ONLY ON SUCCESS. A failed wait means the render may still be running
		 * -- g_mglv3d_last_render_wait_result is sticky precisely because that
		 * state never resolves itself -- so freeing memory it could still be
		 * reading would turn a glitched frame into a corrupted heap. Parked
		 * blocks simply stay parked; they are released at teardown. */
		if (wr == v3d_wait_result_success)
		{
			v3d_texture_drain_parked(&context->device);
			/* Same rule for spill blocks and replaced state_buf blocks:
			 * released only after a successful wait for the job that uses
			 * them -- see v3d_frame.h. */
			v3d_frame_retire(&context->device, &backend->frame);
		}
	}
}

/* The depth buffer's UIF layout, per MESA. uif_block_h is 4 * utile_h, and
 * v3d_utile_height is 4 for both cpp 2 and cpp 4, so uif_block_h is 16 and the
 * record's height field is padded_height / (2 * utile_h) = padded_height / 8.
 * XOR tiling applies only when the padded height is a whole number of page
 * caches of UIF block rows (v3d_resource.c's own test); asserting it otherwise
 * makes the hardware flip a column address bit the layout does not account
 * for. See MESA v3dv_image.c:243 and v3dvx_cmd_buffer.c:196. */
#define MGLV3D_UIF_PADDED_H(h)  V3D_ALIGN_UP((ULONG)(h), 16)
#define MGLV3D_UIF_HEIGHT_UB(h) (MGLV3D_UIF_PADDED_H(h) / 8)
#define MGLV3D_UIF_FORMAT(h) \
	(((MGLV3D_UIF_PADDED_H(h) / 16) % 32) == 0 ? V3D_MEMORY_FORMAT_UIF_XOR \
	                                           : V3D_MEMORY_FORMAT_UIF_NO_XOR)

static v3d_wait_result gl_FramePresent(GLcontext context); /* forward decl -- gl_FrameBegin's force_new_pass branch below calls this directly, defined further down this file */

void gl_FrameBegin(GLcontext context)
{
	V3DContext* backend = &context->backend;
	GLboolean continues_split = GL_FALSE;

	if (backend->frame_active)
	{
		if (!backend->force_new_pass)
			return;

		/* A render-pass split was requested: force_new_pass is set by
		 * GLClear when a full-drawable clear arrives mid-pass with geometry
		 * already binned, by MGLReadbackBegin, and by texture.c's
		 * tex_SyncBeforeModify. Finalize the in-progress pass for real right
		 * now instead of silently no-op'ing (the normal behavior above), so
		 * what follows gets a genuine fresh binning pass with its own real
		 * depth clear. See force_new_pass's own comment (v3d_context.h) for
		 * the full picture, including why the finalized pass stores into
		 * scratch_color_mem instead of the real screen. */
		backend->force_new_pass = FALSE;

		if (v3d_backend_alloc_scratch_color(&context->device, backend) < 0)
		{
			/* Allocation failed (out of memory) -- degrade gracefully:
			 * skip the intermediate finalize entirely, since the pass would
			 * have nowhere to store. The pass carries on unsplit for this one
			 * frame instead of crashing or hanging, and a readback split
			 * reads the render target without this frame's unrendered draws
			 * (MGLReadbackBegin). */
			return;
		}

		backend->doing_intermediate_pass = TRUE;
		gl_FramePresent(context);
		backend->doing_intermediate_pass = FALSE;
		continues_split = GL_TRUE;
		/* fall through to the normal reset below -- starts the resuming
		 * view's own fresh pass exactly as if frame_active had been FALSE
		 * to begin with. */
	}

	MGLFlushPendingRender(context);

	/* No bitmap lock is needed here: everything below (the CL buffer resets,
	 * then the binning preamble -- TileBinningModeCfg/FLUSH_VCD_CACHE/
	 * OcclusionQueryCounter/START_TILE_BINNING) never reads context->
	 * vmembase/bprow, only backend->width/height and this driver's own
	 * CPU-side CL buffers. The lock only becomes load-bearing once something
	 * actually consumes vmembase/bprow, which first happens in
	 * gl_FramePresent's INDIRECT list (LoadTileBufferGeneral/
	 * StoreTileBufferGeneral) -- see that function's own comment for the
	 * acquire point. The release side is MGLFlushPendingRender -- the call
	 * just above, or whichever other one runs first -- once that frame's
	 * render is confirmed done by the GPU. */

	v3d_cl_reset(&backend->tile_list_mem[backend->build_slot], &backend->tile_list_buf[backend->build_slot]);
	v3d_cl_reset(&backend->binning_mem[backend->build_slot], &backend->binning_buf[backend->build_slot]);
	v3d_cl_reset(&backend->render_mem[backend->build_slot], &backend->render_buf[backend->build_slot]);
	v3d_cl_reset(&backend->state_mem[backend->build_slot], &backend->state_buf[backend->build_slot]);

	/* The CLs this slot held are gone as of the four resets above, so every
	 * cache keyed on g_v3d_cl_generation (texture state, the MESA-style packet
	 * dedup in draw.c) must see a new value BEFORE the first draw of this pass.
	 * gl_FramePresent bumps it at its build_slot flip too; bumping
	 * here as well makes "new CL => new generation" hold by construction,
	 * including for a dropped frame that reuses its slot without a flip.
	 * Monotonic, so an extra increment can never alias a cached value. */
	{ extern v3d_u32 g_v3d_cl_generation; g_v3d_cl_generation++; }

	backend->current_buf = &backend->binning_buf[backend->build_slot];
	SetBuffer(backend, &backend->binning_buf[backend->build_slot]);

	/* MESA-exact: NUMBER_OF_LAYERS=1 before the binning mode
	 * configuration, as MESA's v3d_start_binning emits for every job
	 * (v3dx_draw.c:58-65). */
	NumberOfLayers(backend, 1);
	TileBinningModeCfg(backend, v3d_TILE_ALLOCATION_INITIAL_BLOCK_SIZE_64B, v3d_TILE_ALLOCATION_BLOCK_SIZE_64B,
	                    1, V3D_INTERNAL_BPP_32, FALSE, FALSE, backend->width, backend->height);
	DoCommand(backend, v3d_OP_FLUSH_VCD_CACHE);
	OcclusionQueryCounter(backend, 0);
	DoCommand(backend, v3d_OP_START_TILE_BINNING);

	backend->frame_active = TRUE;
	/* Early-Z starts UNDECIDED every frame and is accumulated by each draw
	 * (gl_EmitPrimitiveV3D) -- see ez_state's comment (v3d_context.h). */
	backend->ez_state = V3D_EZ_UNDECIDED;
	backend->first_ez_state = V3D_EZ_UNDECIDED;
	backend->pending_clear_color = FALSE;
	backend->pending_clear_depth = FALSE;
	backend->frame_corrupted = FALSE;
	backend->draw_state_configured = FALSE;
	/* See PassContinuesSplit (context.h) and the depth load/store in
	 * gl_FramePresent. */
	context->PassContinuesSplit = continues_split;
}

static v3d_wait_result gl_FramePresent(GLcontext context)
{
	V3DContext* backend = &context->backend;
	UWORD width = backend->width;
	UWORD height = backend->height;
	ULONG tilesX = backend->frame.tilesX, tilesY = backend->frame.tilesY;
	ULONG startibuffer, endibuffer;
	ULONG supertile_w, supertile_h, frame_w_supertile, frame_h_supertile;
	ULONG tile_alloc_off;
	ULONG max_supertile_x, max_supertile_y;
	ULONG sx, sy;
	const ULONG tile_width = 64, tile_height = 64;
	const ULONG max_supertiles = 256;
	UBYTE clearColor = backend->pending_clear_color;
	UBYTE clearDepth = backend->pending_clear_depth;
	v3d_wait_result wr;
	UBYTE early_zs_clear;

	/* MESA's job->early_zs_clear (v3dx_rcl.c:751-755): depth is cleared,
	 * not loaded and not stored, so TILE_RENDERING_MODE_CFG_COMMON's
	 * early_depth_stencil_clear does the clearing and the CLEAR_TILE_BUFFERS
	 * packets leave their Z/S bit clear. Here depth is loaded iff it is not
	 * cleared, and stored iff (intermediate pass || depth_persist_seen ||
	 * (not cleared && not continuing a split)) -- the condition the generic
	 * list below uses for the STORE -- so with depth cleared this reduces to
	 * the three terms. */
	early_zs_clear = (clearDepth &&
	                  !backend->doing_intermediate_pass && !backend->depth_persist_seen) ? TRUE : FALSE;

	/* A pending scratch composite takes precedence over a later clear
	 * request. pending_clear_color is a SINGLE flag for the entire
	 * accumulated frame, set by any GLClear in it and reset only by
	 * gl_FrameBegin -- it isn't scoped to just the
	 * view that's about to present, so a GLClear(GL_COLOR_BUFFER_BIT)
	 * issued by any later view in the same accumulated pass flips it to
	 * TRUE for the frame's real, final gl_FramePresent. That would skip
	 * the color Load entirely (see the `if (!clearColor)` block below) and
	 * clear instead, throwing away the intermediate pass's output before it
	 * can be composited. Force clearColor FALSE (real Load, no hardware
	 * clear-color command) whenever has_scratch_color is true, regardless
	 * of what pending_clear_color ended up holding by the time this frame
	 * actually presents. */
	if (backend->has_scratch_color)
		clearColor = FALSE;
	extern int g_mglv3d_frame_number;

	{
#ifndef MGLV3D_NO_FRAME_CENSUS
		/* Guarded where draw.c updates it -- see there. */
		extern int g_mglv3d_frame_prim_calls, g_mglv3d_frame_prim_verts, g_mglv3d_frame_prim_maxcount;
		extern UBYTE g_mglv3d_frame_prim_types_seen;
#ifdef MGLV3D_FRAMEPROF
		/* Before the zeroing below, which would otherwise leave the report
		 * reading nothing. */
		g_fp_draws += (ULONG)g_mglv3d_frame_prim_calls;
		g_fp_verts += (ULONG)g_mglv3d_frame_prim_verts;
		if ((ULONG)g_mglv3d_frame_prim_maxcount > g_fp_maxcount)
			g_fp_maxcount = (ULONG)g_mglv3d_frame_prim_maxcount;
#endif
		g_mglv3d_frame_prim_calls = 0;
		g_mglv3d_frame_prim_verts = 0;
		g_mglv3d_frame_prim_maxcount = 0;
		g_mglv3d_frame_prim_types_seen = 0;
#endif
		/* NOT guarded: this is the bin generation V3DTexture.last_draw_frame
		 * keys its reuse hazard on, and it must advance in every build. */
		g_mglv3d_frame_number++;

#ifdef MGLV3D_FRAMEPROF
#ifndef MGLV3D_FP_FRAMES
#define MGLV3D_FP_FRAMES 1000UL
#endif
		if (!g_fp_blockStarted)
			mglv3d_fp_calibrate();

		if ((g_mglv3d_frame_number % MGLV3D_FP_FRAMES) == 0)
		{
			ULONG  n    = MGLV3D_FP_FRAMES;
			double secs = mglv3d_fp_secs_since_block();
			double rp   = g_fp_us_per_read * (double)g_fp_rwait_iters / (double)n;
			double bp   = g_fp_us_per_read * (double)g_fp_bwait_iters / (double)n;
			double fr   = (secs > 0.0) ? secs * 1000000.0 / (double)n : 0.0;

			/* The share is what decides whether GPU work is worth doing in
			 * THIS application -- the same wait is a sixth of a 9 ms frame and
			 * a twentieth of a 23 ms one, so the figure must come from the run
			 * itself and never from another game's frame.
			 *
			 * With no clock the shares are not printed at all: a zero frame
			 * time once produced "CPU not waiting -1721 us = 0 percent",
			 * which reads as data and is not. SPINS ARE ALWAYS REPORTED --
			 * they are what the hardware did, and they need no calibration. */
			if (fr > 0.0)
			{
				E(("FPROF >>> frame %ld us (%ld fps): GPU wait %ld us = %ld percent of it <<<\n",
				   (LONG)fr, (LONG)(1000000.0 / fr), (LONG)(rp + bp),
				   (LONG)(100.0 * (rp + bp) / fr)));
				E(("FPROF     CPU not waiting %ld us = %ld percent\n",
				   (LONG)(fr - rp - bp), (LONG)(100.0 * (fr - rp - bp) / fr)));
			}
			else
			{
				E(("FPROF >>> NO FRAME CLOCK -- spins only, shares unavailable <<<\n"));
			}
			E(("FPROF     render wait  %lu spins a frame, entered on %lu of %lu frames\n",
			   g_fp_rwait_iters / n, g_fp_rwait_calls, n));
			E(("FPROF     binning wait %lu spins a frame, entered on %lu of %lu frames\n",
			   g_fp_bwait_iters / n, g_fp_bwait_calls, n));
			E(("FPROF     one spin = %ld ns, so %ld us and %ld us\n",
			   (LONG)(g_fp_us_per_read * 1000.0), (LONG)rp, (LONG)bp));
			/* What the application hands the driver. Zero here means the
			 * census was compiled out, NOT that the game issued no draws. */
			E(("FPROF     work: %lu draws a frame, %lu verts a frame, biggest batch %lu\n",
			   g_fp_draws / n, g_fp_verts / n, g_fp_maxcount));
			{
				/* The five busiest fragment shader slots. Slot numbers, not
				 * names -- a name table would be 97 strings in the library
				 * for a diagnostic, and the slots map from v3d_assembler.c. */
				extern ULONG g_mglv3d_frag_shader_draws[128];
				ULONG top[5], ts[5], i, j;
				for (i = 0; i < 5; ++i) { top[i] = 0; ts[i] = 0; }
				for (i = 0; i < 128; ++i)
				{
					if (!g_mglv3d_frag_shader_draws[i])
						continue;
					for (j = 0; j < 5; ++j)
					{
						if (g_mglv3d_frag_shader_draws[i] > top[j])
						{
							ULONG k;
							for (k = 4; k > j; --k) { top[k] = top[k-1]; ts[k] = ts[k-1]; }
							top[j] = g_mglv3d_frag_shader_draws[i];
							ts[j]  = i;
							break;
						}
					}
				}
				E(("FPROF     busiest frag shaders: %lu:%lu  %lu:%lu  %lu:%lu  %lu:%lu  %lu:%lu  (slot:draws a frame)\n",
				   ts[0], top[0] / n, ts[1], top[1] / n, ts[2], top[2] / n,
				   ts[3], top[3] / n, ts[4], top[4] / n));
				for (i = 0; i < 128; ++i)
					g_mglv3d_frag_shader_draws[i] = 0;
			}

			g_fp_rwait_iters = g_fp_rwait_calls = 0;
			g_fp_bwait_iters = g_fp_bwait_calls = 0;
			g_fp_draws = g_fp_verts = g_fp_maxcount = 0;
		}
#endif

#ifdef MGLV3D_PERFCOUNTERS
		/* The fragment-shading figure a run is compared against. 2,702,895 is
		 * glquake's; override it on the build line for another game or another
		 * baseline. */
#ifndef MGLV3D_PCTR_BASELINE
#define MGLV3D_PCTR_BASELINE 2702895UL
#endif
		/* FRAMES PER BLOCK. 100 was too few: a block then covers one stretch
		 * of the demo, the scene varies enormously within a run (core swung
		 * 3.4M..9.8M a frame), and two runs' blocks are not comparable. A
		 * thousand averages over enough scene that the per-block scatter stops
		 * swamping the effect being measured. */
#ifndef MGLV3D_PCTR_FRAMES
#define MGLV3D_PCTR_FRAMES 1000UL
#endif
		/* v3d_init has enabled these since the beginning and nothing has ever
		 * read one -- V3D_PCTR had no read site anywhere in the tree. One
		 * snapshot a frame here, deltas accumulated, a line every 100 frames
		 * so the output is about one a second rather than one a frame.
		 *
		 * CLE bin and render (slots 12 and 13) are the KNOWN-POSITIVE: both
		 * must be non-zero with render well above bin. If they read zero the
		 * event map is wrong, not the shaders -- nothing in this driver had
		 * ever read a counter, so the mapping itself is unproven until a run
		 * shows those two alive. */
		{
			static ULONG pc_prev[16];
			static ULONG pc_sum[16];
			static ULONG pc_n;
			ULONG pc_i, pc_now;

			for (pc_i = 0; pc_i < 16; pc_i++)
			{
				pc_now = LE32(V3D_V4_PCTR(pc_i));
				pc_sum[pc_i] += pc_now - pc_prev[pc_i];  /* 32-bit wrap subtracts correctly */
				pc_prev[pc_i] = pc_now;
			}
			if (++pc_n >= MGLV3D_PCTR_FRAMES)
			{
				/* THE ANSWER FIRST, AND NAMED IN FULL. An earlier version of
				 * this printed `frag` and `fragstall` side by side on one
				 * line, which is two different things sharing a prefix and is
				 * nobody's job to disentangle. The headline is the only line
				 * that has to be read; the rest is detail below it.
				 *
				 * MGLV3D_PCTR_BASELINE is the measured fragment-shading figure
				 * to compare against, so the percentage is computed here
				 * rather than by hand. */
				ULONG fsh = pc_sum[4] / pc_n;
				ULONG vsh = pc_sum[3] / pc_n;
				LONG  pct = (LONG)(((LONG)fsh - (LONG)MGLV3D_PCTR_BASELINE) * 100L
				                   / (LONG)MGLV3D_PCTR_BASELINE);

				E(("PCTR >>> FRAGMENT_SHADING = %lu   baseline %lu   %ld percent <<<\n",
				   fsh, (ULONG)MGLV3D_PCTR_BASELINE, pct));
				E(("PCTR     vertex_shading   = %lu   (fragment is %lu x vertex)\n",
				   vsh, vsh ? (fsh / vsh) : 0));
				E(("PCTR     stalled: fragment=%lu vertex=%lu tmu=%lu scoreboard=%lu varying=%lu\n",
				   pc_sum[6] / pc_n, pc_sum[5] / pc_n, pc_sum[7] / pc_n,
				   pc_sum[8] / pc_n, pc_sum[9] / pc_n));
				E(("PCTR     cycles: core=%lu valid_instr=%lu idle=%lu vpm_stall=%lu\n",
				   pc_sum[0] / pc_n, pc_sum[1] / pc_n, pc_sum[2] / pc_n,
				   (pc_sum[10] + pc_sum[11]) / pc_n));
				E(("PCTR     cle: bin=%lu render=%lu   icache_miss=%lu of %lu\n",
				   pc_sum[12] / pc_n, pc_sum[13] / pc_n,
				   pc_sum[15] / pc_n, pc_sum[14] / pc_n));
				for (pc_i = 0; pc_i < 16; pc_i++)
					pc_sum[pc_i] = 0;
				pc_n = 0;
			}
		}
#endif
	}

	/* TEXTURE RENAMING: everything parked so far is about to be
	 * named by the command list this present submits, so it becomes eligible
	 * for release at the NEXT successful render wait -- never before.
	 *
	 * Marked at the TOP, deliberately, rather than beside the submit. If this
	 * present goes on to drop the frame (frame_corrupted, CL overflow, no
	 * submit task) no CL is submitted at all, so those blocks are
	 * named by nothing and are equally safe to release at the next wait.
	 * Marking only at the submit would strand them until teardown on exactly
	 * the paths where memory is already under stress. */
	v3d_texture_parked_mark_submitted(&context->device);

	if (!backend->frame_active)
		return v3d_wait_result_success; /* nothing accumulated -- e.g. mglSwitchDisplay called twice in a row */

	/* A draw call earlier this frame (gl_EmitPrimitiveV3D, draw.c) found its
	 * own fragment-uniform stream address had gone stale mid-build (a
	 * state_buf regrow split it across two physical blocks) and flagged the
	 * whole frame rather than submit a shader state record that would feed a
	 * garbage TMU texture-fetch address to the binner: that costs a permanent
	 * binning-flush-count stall, not just a wrong-colour glitch -- see
	 * frame_corrupted's own comment (v3d_context.h). Checked here, before
	 * lock acquisition even happens -- a frame that's not going to be
	 * submitted needs neither the lock nor any of the finalize/submit work
	 * below. */
	if (backend->frame_corrupted)
	{
		E_FEW(("gl_FramePresent: frame %lu -- a draw call's fragment uniform stream went stale mid-build (state_buf regrow race) -- dropping frame, not submitting\n",
		   (ULONG)g_mglv3d_frame_number));
		{
			E_FEW(("  DROP DIAG: build_slot=%d state_buf[slot].capacity=%ld state_buf[slot].used=%ld state_mem[slot].size=%ld\n",
				(int)backend->build_slot, (LONG)backend->state_buf[backend->build_slot].capacity,
				(LONG)backend->state_buf[backend->build_slot].used, (LONG)backend->state_mem[backend->build_slot].size));
		}
		s_mglv3d_frame_dropped_pending_compare = GL_TRUE;
		backend->frame_active = FALSE;

		/* Discard any pending scratch composite when a frame is dropped.
		 *
		 * has_scratch_color is cleared by the next color LOAD step (see its
		 * consumption site's own comment further down), and that step lives
		 * BELOW this early return -- so without this, a dropped frame would
		 * leave the flag set and the next frame would load an earlier
		 * frame's intermediate-pass output out of scratch_color_mem instead
		 * of reading the render target.
		 *
		 * Discarding rather than carrying it forward is the correct choice:
		 * the scratch holds output belonging to a frame that no longer
		 * exists, so compositing it into a later, unrelated frame is exactly
		 * the staleness the flag exists to prevent.
		 *
		 * The sibling early return above (!frame_active) deliberately does
		 * NOT do this -- there no pass exists to composite into yet, so the
		 * scratch content is still legitimately pending for whichever real
		 * pass comes next. */
		backend->has_scratch_color = FALSE;
		g_mglv3d_frames_dropped++;

		return v3d_wait_result_error_detected;
	}

	/* No lock is taken here and none is held across this function: the submit
	 * task owns the bitmap lock end to end (see MGLSubmitter above), which is
	 * what makes every drop path below incapable of stranding it. The two
	 * commands that embed the render target address
	 * (LoadTileBufferGeneral/StoreTileBufferGeneral) take it from
	 * context->vmembase/bprow as last confirmed under a lock, and the task
	 * re-reads both inside its own lock before the GPU sees them. */

	/* Finalize binning -- draw.c's terminal functions have already
	 * appended whatever glShaderState/VertexArrayPrims calls this frame
	 * needed into backend->binning_buf since gl_FrameBegin. */
	backend->current_buf = &backend->binning_buf[backend->build_slot];
	SetBuffer(backend, &backend->binning_buf[backend->build_slot]);
	DoCommand(backend, v3d_OP_FLUSH);

	/* ================= INDIRECT ================= */
	backend->current_buf = &backend->tile_list_buf[backend->build_slot];
	SetBuffer(backend, &backend->tile_list_buf[backend->build_slot]);

	startibuffer = CurrentBufferAddress(backend);

	DoCommand(backend, v3d_OP_TILE_COORDINATES_IMPLICIT);

	/* When the app skips glClear() for a given buffer, V3D semantics require
	 * LOADING that buffer's existing content from system memory here
	 * (between TILE_COORDINATES_IMPLICIT and END_OF_LOADS) -- see
	 * LoadTileBufferGeneral's own comment. Emit nothing and the on-chip tile
	 * buffer keeps whatever was left over from rendering the PREVIOUS tile
	 * in this same sweep, not this tile's real prior framebuffer content.
	 * Parameters mirror each buffer's own StoreTileBufferGeneral call just
	 * below exactly (same memory_format/image_format/r_b_swap/stride/address
	 * -- load and store describe the SAME physical layout, just opposite
	 * transfer directions). Only load a buffer that ISN'T about to be
	 * cleared -- loading and clearing the same buffer in one tile pass is
	 * redundant/conflicting, matching MESA's own mutually-exclusive
	 * load/clear bit tracking. */
	if (!clearColor)
	{
		/* has_scratch_color means an earlier intermediate pass this frame
		 * stored its color output into scratch_color_mem instead of the real
		 * screen -- load from there instead of context->vmembase, so this
		 * pass's own opaque geometry composites over that output via
		 * ordinary depth testing. Consumed here (cleared right after) so a
		 * later, unrelated ordinary frame never mistakenly loads stale
		 * scratch content. Independent of doing_intermediate_pass: a SECOND
		 * intermediate pass needs to chain off the first one's output
		 * exactly the same way the final pass does. */
		if (backend->has_scratch_color)
		{
			LoadTileBufferGeneral(backend, v3d_RENDER_TARGET_0, V3D_MEMORY_FORMAT_RASTER, FALSE,
			                       V3D_DECIMATE_MODE_SAMPLE_0, V3D_OUTPUT_IMAGE_FORMAT_RGBA8,
			                       FALSE, FALSE, MGLV3D_RBSWAP(context), backend->scratch_stride, 0, (ULONG)backend->scratch_color_mem.hostptr);
			backend->has_scratch_color = FALSE;
		}
		else
		{
			/* Double buffering STORES into the back buffer, which vmembase names,
			 * and must LOAD from the one on display -- the back buffer still holds
			 * the frame before last. Single buffer loads and stores one address. */
			ULONG loadBase   = context->vmembase;
			ULONG loadStride = context->bprow;

			if (context->NumBuffers >= 2)
			{
				/* The most recent frame, which is the one on display -- except
				 * when it is held back to be shown next frame, and then the
				 * displayed buffer is a frame older still. */
				int src = (context->FlipBehind && context->PendingShow >= 0)
				        ? context->PendingShow : context->ShownNr;

				loadBase   = context->BufVmembase[src];
				loadStride = context->BufBprow[src];
			}

			LoadTileBufferGeneral(backend, v3d_RENDER_TARGET_0, V3D_MEMORY_FORMAT_RASTER, FALSE,
			                       V3D_DECIMATE_MODE_SAMPLE_0, V3D_OUTPUT_IMAGE_FORMAT_RGBA8,
			                       FALSE, FALSE, MGLV3D_RBSWAP(context), loadStride, 0, loadBase);
		}
	}
	if (!clearDepth)
	{
		/* This frame is reading depth it did not clear, so the app relies on
		 * the buffer persisting across frames -- store it from now on, for
		 * good. See depth_persist_seen's own comment (v3d_context.h). Set
		 * BEFORE the store below is emitted, so this very frame stores and
		 * only the one frame that got here first can be wrong.
		 *
		 * Not for a pass that continues a split frame: it loads the depth
		 * its own frame's intermediate pass just stored, which says nothing
		 * about depth persisting across frames (PassContinuesSplit,
		 * context.h). */
		if (!context->PassContinuesSplit)
			backend->depth_persist_seen = TRUE;

		LoadTileBufferGeneral(backend, v3d_Z, MGLV3D_UIF_FORMAT(height), FALSE,
		                       V3D_DECIMATE_MODE_SAMPLE_0,
		                       (backend->zbuffer_bits == 16)
		                           ? V3D_OUTPUT_IMAGE_FORMAT_D16
		                           : V3D_OUTPUT_IMAGE_FORMAT_D32F,
		                       FALSE, FALSE, FALSE, MGLV3D_UIF_HEIGHT_UB(height), 0, (ULONG)backend->zbuffer_mem.hostptr);
	}

	DoCommand(backend, v3d_OP_END_OF_LOADS);
	PrimListFormat(backend, v3d_LIST_TRIANGLES, FALSE);
	SetInstanceid(backend, 0);
	BranchToImplicitTileList(backend, 0);

	/* An intermediate pass stores into scratch_color_mem instead of the
	 * real, already-visible screen -- see force_new_pass's comment
	 * (v3d_context.h) for why (in single-buffer mode there is no back buffer
	 * to hide it behind, and storing an early-finalized pass straight into
	 * the visible screen flickers). The final pass
	 * (doing_intermediate_pass FALSE) always stores to the real screen. */
	if (backend->doing_intermediate_pass)
	{
		StoreTileBufferGeneral(backend, v3d_RENDER_TARGET_0, V3D_MEMORY_FORMAT_RASTER, FALSE,
		                        V3D_DITHER_MODE_NONE, V3D_DECIMATE_MODE_SAMPLE_0, V3D_OUTPUT_IMAGE_FORMAT_RGBA8,
		                        FALSE, FALSE, MGLV3D_RBSWAP(context), backend->scratch_stride, 0, (ULONG)backend->scratch_color_mem.hostptr);
		/* has_scratch_color is NOT set here -- the CL buffer overflow check
		 * further down can still drop this whole frame before it's ever
		 * actually submitted to the GPU, in which case scratch_color_mem
		 * never really gets written. Set only once we know this pass is
		 * actually reaching SUBMIT, right alongside render_pending. */
	}
	else
	{
		/* GL_DITHER: base MiniGL passed it to Warp3D (W3D_DITHERING, on at
		 * context creation, as GL's default is). V3D dithers at store time,
		 * so only this store -- the finished frame -- follows the flag, as it
		 * stands when the frame is presented (one value per frame, like
		 * POINT_SIZE and LINE_WIDTH per pass). The scratch store above and a
		 * readback's own pass stay undithered: a split frame is stored here
		 * again at its end, and a read must return what the frame holds. The
		 * output is RGBA8, the same precision the tile buffer renders at, so
		 * the hardware has no finer value to dither from. */
		StoreTileBufferGeneral(backend, v3d_RENDER_TARGET_0, V3D_MEMORY_FORMAT_RASTER, FALSE,
		                        context->Dither_State ? V3D_DITHER_MODE_RGBA : V3D_DITHER_MODE_NONE,
		                        V3D_DECIMATE_MODE_SAMPLE_0, V3D_OUTPUT_IMAGE_FORMAT_RGBA8,
		                        FALSE, FALSE, MGLV3D_RBSWAP(context), context->bprow, 0, context->vmembase);
	}

	/* Skip the depth store when nothing can read it back. It exists only to
	 * serve a later frame that loads depth, so it is redundant when this
	 * frame cleared depth AND no frame has ever loaded it. See
	 * depth_persist_seen's comment (v3d_context.h) for why this cannot be
	 * made perfectly safe and what the one-frame cost is.
	 *
	 * The INTERMEDIATE pass always stores: a split frame's second pass can
	 * load the depth its first pass wrote, so that one is load-bearing within
	 * the frame no matter what the flags say. The pass that CONTINUES a split
	 * loads depth without that meaning a later frame will, so its load alone
	 * does not force a store (PassContinuesSplit, context.h). */
	if (backend->doing_intermediate_pass || backend->depth_persist_seen ||
	    (!clearDepth && !context->PassContinuesSplit))
	{
		StoreTileBufferGeneral(backend, v3d_Z, MGLV3D_UIF_FORMAT(height), FALSE,
		                        V3D_DITHER_MODE_NONE, V3D_DECIMATE_MODE_SAMPLE_0,
		                        (backend->zbuffer_bits == 16)
		                            ? V3D_OUTPUT_IMAGE_FORMAT_D16
		                            : V3D_OUTPUT_IMAGE_FORMAT_D32F,
		                        FALSE, FALSE, FALSE, MGLV3D_UIF_HEIGHT_UB(height), 0, (ULONG)backend->zbuffer_mem.hostptr);
	}

	/* MESA-exact, v3dx_rcl.c:325-336: "GFXH-1461/GFXH-1689:
	 * The per-buffer store command's clear buffer bit is broken for
	 * depth/stencil. In addition, the clear packet's Z/S bit is broken, but
	 * the RTs bit ends up clearing Z/S." So MESA on 4.2 emits the packet
	 * only when something is cleared, always with clear_all_render_targets
	 * set, and with the Z/S bit = !early_zs_clear. Colour is LOADed at the
	 * start of every tile whenever it is not cleared (above), and this
	 * packet sits after the STORE, so clearing the tile buffer here is
	 * invisible. The obvious (z=clearDepth, rt=clearColor) form is the exact
	 * path MESA avoids. */
	if (clearDepth || clearColor)
		ClearTileBuffers(backend, early_zs_clear ? FALSE : TRUE, TRUE);
	DoCommand(backend, v3d_OP_END_OF_TILE_MARKER);
	DoCommand(backend, v3d_OP_RETURN_FROM_SUB_LIST);

	endibuffer = CurrentBufferAddress(backend);

	/* ================= RENDER ================= */
	backend->current_buf = &backend->render_buf[backend->build_slot];
	SetBuffer(backend, &backend->render_buf[backend->build_slot]);

	/* Early-Z direction and disable, both derived per frame -- MESA's own
	 * switch on first_ez_state (v3dx_rcl.c). UNDECIDED maps to
	 * LT_LE-and-enabled exactly as MESA does, since a frame where nothing
	 * picked a direction is free to use either. See ez_state's comment
	 * (v3d_context.h).
	 *
	 * ERRATUM GFXH-1918, from MESA's v3d_update_job_ez: the early-Z buffer
	 * can load incorrect depth values when the frame has an ODD width or
	 * height. Kept, and still reachable, since a windowed mode can be any
	 * size. MESA's other half of the same erratum -- a 16-bit MULTISAMPLED
	 * depth buffer -- does not apply here: this driver does not
	 * multisample. */
	{
		UBYTE ez = backend->first_ez_state;
		UBYTE ez_dir = (ez == V3D_EZ_GT_GE) ? v3d_EARLY_Z_DIRECTION_GT_GE
		                                    : v3d_EARLY_Z_DIRECTION_LT_LE;
		UBYTE ez_off = (ez == V3D_EZ_DISABLED) ? TRUE : FALSE;

		if ((width & 1) || (height & 1))
			ez_off = TRUE;

		/* Z-buffer precision is per-context (mglChooseZBufferDepth, latched at
		 * context init because zbuffer_mem is sized from it). All three CL sites that name the
		 * depth format -- this one and the Load/Store pair in the generic
		 * tile list -- must agree, or the hardware reads the buffer back in
		 * a different format than it wrote. */
		/* early_depth_stencil_clear = MESA's job->early_zs_clear
		 * (v3dx_rcl.c:751-755): depth cleared, not loaded, not stored --
		 * the hardware clears Z/S per tile itself and the clear packets'
		 * Z/S bit is left clear. Computed once in gl_FramePresent above. */
		TileRenderingModeCFGCommon(backend, 1, width, height, v3d_RENDER_TARGET_MAXIMUM_32BPP,
		                            FALSE, FALSE, ez_dir, ez_off,
		                            (backend->zbuffer_bits == 16)
		                                ? V3D_INTERNAL_TYPE_DEPTH16
		                                : V3D_INTERNAL_TYPE_DEPTH32F, early_zs_clear);
	}
	/* context->ClearColor is packed 0xAARRGGBB (GLClearColor, as in the
	 * original MiniGL -- Warp3D's own convention).
	 * v3d_commands.c's TileRenderingModeCFGClearColorsPart1 wants ABGR
	 * (its own "//abgr" comment on clear_color_low_32_bits), so swap R/B
	 * here, at the point of use, rather than changing GLClearColor's own
	 * packing.
	 *
	 * Read backend->clear_color_value/clear_depth_value (snapshotted by
	 * GLClear() at call time), NOT context->ClearColor/ClearDepth live --
	 * an app may call glClearColor()/glClearDepth() again between its
	 * glClear() and the present that finally consumes it, and the clear
	 * must use the value that was current at the glClear(). */
	{
		ULONG argb = backend->clear_color_value;
		ULONG abgr = (argb & 0xFF00FF00UL) | ((argb & 0x00FF0000UL) >> 16) | ((argb & 0x000000FFUL) << 16);
		TileRenderingModeCFGClearColorsPart1(backend, 0, abgr);
	}
	TileRenderingModeCFGColor(backend, V3D_INTERNAL_BPP_32, V3D_INTERNAL_TYPE_8, 0);
	TileRenderingModeCFGZSClearValues(backend, 0, backend->clear_depth_value);
	TileListInitialBlockSize(backend, v3d_TILE_ALLOCATION_BLOCK_SIZE_64B, TRUE);

	/* From the author's earlier rpiv3d.library -- supertile grid sizing. */
	supertile_w = 1;
	supertile_h = 1;
	for (;;)
	{
		frame_w_supertile = (tilesX + supertile_w - 1) / supertile_w;
		frame_h_supertile = (tilesY + supertile_h - 1) / supertile_h;

		if (frame_w_supertile * frame_h_supertile < max_supertiles)
			break;

		if (supertile_w < supertile_h)
			supertile_w++;
		else
			supertile_h++;
	}

	tile_alloc_off = 0;

	Multicore_Rendering_Tile_List_Set_Base(backend, ((ULONG)backend->tile_alloc_mem.hostptr + tile_alloc_off), 0);
	MulticoreRenderingSupertileCFG(backend, supertile_w, supertile_h, frame_w_supertile,
	                                frame_h_supertile, 1, FALSE, FALSE, tilesY, tilesX);

	TileCoordinates(backend, 0, 0);
	DoCommand(backend, v3d_OP_END_OF_LOADS);
	StoreTileBufferGeneral(backend, v3d_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	/* MESA's initial dummy-tile clear (v3dx_rcl.c:645-650): always emitted,
	 * RT bit set, Z/S bit = !early_zs_clear. See the generic-list site. */
	ClearTileBuffers(backend, early_zs_clear ? FALSE : TRUE, TRUE);
	DoCommand(backend, v3d_OP_END_OF_TILE_MARKER);

	TileCoordinates(backend, 0, 0);
	DoCommand(backend, v3d_OP_END_OF_LOADS);
	StoreTileBufferGeneral(backend, v3d_NONE, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
	DoCommand(backend, v3d_OP_END_OF_TILE_MARKER);
	DoCommand(backend, v3d_OP_FLUSH_VCD_CACHE);

	StartAddressOfGenericTileList(backend, startibuffer, endibuffer);

	max_supertile_x = (width - 1) / (tile_width * supertile_w);
	max_supertile_y = (height - 1) / (tile_height * supertile_h);

	for (sy = 0; sy <= max_supertile_y; sy++)
	{
		for (sx = 0; sx <= max_supertile_x; sx++)
		{
			Supertile_Coordinates(backend, sx, sy);
		}
	}

	DoCommand(backend, v3d_OP_END_OF_RENDERING);


	/* Any of the four per-frame CL buffers overflowing (binning_buf/
	 * state_buf during this frame's own draw calls, or render_buf/
	 * tile_list_buf during the INDIRECT/RENDER list building just above)
	 * means this frame's control list is truncated/corrupt --
	 * v3d_buffer_claim_memory keeps every unconditional field write
	 * memory-safe (scratch fallback instead of NULL), but submitting a
	 * truncated CL to the GPU is still unsafe. Drop the whole frame here
	 * instead -- a dropped/glitched frame is far better than a hard hang
	 * requiring a power cycle. */
	if (backend->binning_buf[backend->build_slot].overflowed || backend->state_buf[backend->build_slot].overflowed ||
	    backend->render_buf[backend->build_slot].overflowed || backend->tile_list_buf[backend->build_slot].overflowed)
	{
		E_FEW(("gl_FramePresent: a CL buffer overflowed this frame (binning=%ld state=%ld render=%ld tile_list=%ld) -- dropping frame, not submitting\n",
		   (LONG)backend->binning_buf[backend->build_slot].overflowed, (LONG)backend->state_buf[backend->build_slot].overflowed,
		   (LONG)backend->render_buf[backend->build_slot].overflowed, (LONG)backend->tile_list_buf[backend->build_slot].overflowed));
		/* Nothing to release: this function holds no lock, and
		 * context->bitmapLock belongs to MGLLockBack now, so touching it here
		 * would unlock a bitmap the application still holds. */
		backend->frame_active = FALSE;
		g_mglv3d_frames_dropped++;
		return v3d_wait_result_error_detected;
	}

	/* ================= SUBMIT ================= */
	D(("gl_FramePresent: about to call v3d_context_flush_for_dma\n"));
	v3d_context_flush_for_dma(&context->device, backend);
	D(("gl_FramePresent: flush_for_dma returned, about to call v3d_invalidate_caches (1st)\n"));
	v3d_invalidate_caches();


	D(("gl_FramePresent: invalidate_caches (1st) returned, about to call v3d_submit_binning\n"));


	/* Frame pipelining, split submit+wait: this frame's own render (below)
	 * can't start until ITS binning is done (inherent V3D data dependency,
	 * render consumes binning's tile lists), so this wait is unavoidable. */
	{
		v3d_u8 lastFlush = v3d_submit_binning(&context->device, &backend->frame,
		                          (v3d_address)(ULONG)backend->binning_buf[backend->build_slot].start,
		                          (v3d_address)((ULONG)backend->binning_buf[backend->build_slot].start + backend->binning_buf[backend->build_slot].used),
		                          (v3d_address)(ULONG)backend->tile_alloc_mem.hostptr,
		                          (v3d_u32)backend->tile_alloc_mem.size,
		                          (v3d_address)(ULONG)backend->tile_state_mem.hostptr);
		wr = v3d_wait_binning_timeout(&context->device, &backend->frame, lastFlush);
#ifdef MGLV3D_FRAMEPROF
		/* Unavoidable and always on this task -- the render consumes
		 * binning's tile lists, so every frame pays this one. */
		g_fp_bwait_calls++;
		g_fp_bwait_iters += g_mglv3d_binning_wait_iterations;
#endif
	}

	D(("gl_FramePresent: v3d_wait_binning_timeout RETURNED, result=%ld (0=success, 1=error_detected, 2=timed_out)\n", (LONG)wr));

	if (wr != v3d_wait_result_success)
	{
		E_FEW(("gl_FramePresent: frame %lu -- binning wait FAILED, result=%ld (0=success,1=error,2=timeout)\n", (ULONG)g_mglv3d_frame_number, (LONG)wr));
		D(("gl_FramePresent: binning wait failed, result=%ld\n", (LONG)wr));
		/* Nothing to release: this function holds no lock, and the task is
		 * not involved in a frame that never reaches the hand-off. */
		backend->frame_active = FALSE;
		g_mglv3d_frames_dropped++;
		return wr;
	}


	D(("gl_FramePresent: about to call v3d_invalidate_caches (2nd)\n"));
	v3d_invalidate_caches();
	D(("gl_FramePresent: invalidate_caches (2nd) returned, about to call v3d_submit_render\n"));

	/* This is the first real, non-dropped submit after a frame_corrupted
	 * drop -- log the same build_slot/state_buf identity here, so the line
	 * is directly comparable against the DROP DIAG line logged when that
	 * earlier frame was dropped (same slot, if build_slot never flipped in
	 * between). */
	if (s_mglv3d_frame_dropped_pending_compare)
	{
		D(("  NEXT SUBMIT DIAG: build_slot=%d state_buf[slot].capacity=%ld state_buf[slot].used=%ld state_mem[slot].size=%ld render_buf[slot].used=%ld binning_buf[slot].used=%ld\n",
			(int)backend->build_slot, (LONG)backend->state_buf[backend->build_slot].capacity,
			(LONG)backend->state_buf[backend->build_slot].used, (LONG)backend->state_mem[backend->build_slot].size,
			(LONG)backend->render_buf[backend->build_slot].used, (LONG)backend->binning_buf[backend->build_slot].used));
		s_mglv3d_frame_dropped_pending_compare = GL_FALSE;
	}

	if (!MGLSubmitterStart(context))
	{
		E_FEW(("gl_FramePresent: no submit task -- frame dropped\n"));
		backend->frame_active = FALSE;
		backend->has_scratch_color = FALSE;
		g_mglv3d_frames_dropped++;
		return v3d_wait_result_error_detected;
	}

	if (MGLV3D_WINDOW_CACHE_PAIR && context->v3dWindow && !backend->doing_intermediate_pass && context->vmembase)
	{
		/* Window mode, opt-in (MGLV3D_WINDOW_CACHE_PAIR): the GPU is about to
		 * write the window's render target, which the ClipBlit then reads on
		 * the CPU -- CachePreDMA before the write; the matching CachePostDMA
		 * is done by the task, inside its lock (see s_window_dma_addr). */
		ULONG len = context->bprow * (ULONG)height;

		s_window_dma_addr = (APTR)context->vmembase;
		s_window_dma_len  = len;
		CachePreDMA(s_window_dma_addr, &len, 0);
	}

	/* Frame pipelining: the task locks the render target and starts the
	 * render, and this returns without waiting for it -- the CPU moves on to
	 * building the next frame immediately. The completion result is collected
	 * later, by the next MGLFlushPendingRender. Single flag, not per-CL-slot
	 * -- see render_pending's own comment (v3d_context.h) for why. */
	{
		struct MGLSubmitter *s = context->submitter;

		/* The same bitmap choice the old acquire point made: v3dBitMap is THE
		 * off-screen-render-target invariant (windowed, adopted window,
		 * adopted bitmap) and NULL only for fullscreen; double buffering
		 * renders into the back buffer, never the one on display. */
		if (context->v3dBitMap)
			s->bm = context->v3dBitMap;
		else if (context->NumBuffers >= 2)
			s->bm = context->Buffers[context->BufNr]->sb_BitMap;
		else
			s->bm = context->v3dScreen->RastPort.BitMap;

		s->rndStart = (v3d_address)(ULONG)backend->render_buf[backend->build_slot].start;
		s->rndEnd   = (v3d_address)((ULONG)backend->render_buf[backend->build_slot].start + backend->render_buf[backend->build_slot].used);
		s->wantVmembase = context->vmembase;
		s->wantBprow    = context->bprow;

		/* VSYNC (mglEnableSync, off by default), SINGLE BUFFERING ONLY -- see
		 * mgl_ResolveSyncWait. In FRONT of the render, not after the present:
		 * this frame's command lists are already built here, so the wait
		 * overlaps nothing that needs it and the render then starts just after
		 * a blank instead of at an arbitrary point in the scan. After the
		 * present it would instead wait for the next bottom-of-viewport, which
		 * the beam has just passed, and burn a whole field.
		 *
		 * WaitTOF is a library call, so a frame still in flight is collected
		 * first; that flush is a no-op on the normal path, gl_FrameBegin having
		 * already done it. */
		if (context->SyncWait)
		{
			MGLFlushPendingRender(context);
			WaitTOF();
		}

		/* A flip's SafeMessage says the buffer it displaced is off display and
		 * can be rendered into. It arrives a FIELD AFTER THE SWAP, so blocking
		 * for one costs a field that the synchronous call spends inside itself.
		 *
		 * So take back whatever has already arrived without blocking, and block
		 * only while every buffer but the one on display is still in flight --
		 * never at two buffers, and at three only when the application is
		 * running faster than the display. Counted, not a boolean: draining
		 * without counting is what made every frame wait a second field. */
		if (context->dbufPort)
		{
			while (context->flipsOut > 0 && GetMsg(context->dbufPort) != NULL)
				context->flipsOut--;

			/* flipsOut > 0 first, and not only as an optimisation: NumBuffers is
			 * 0 in single-buffer mode, where NumBuffers - 1 is negative and the
			 * comparison alone would block on a port nothing posts to. */
			while (context->flipsOut > 0
			       && context->flipsOut >= context->NumBuffers - 1)
			{
				WaitPort(context->dbufPort);
				while (context->flipsOut > 0 && GetMsg(context->dbufPort) != NULL)
					context->flipsOut--;
			}
		}

		/* Lock and submit both on this task -- no message either way. Every
		 * drop path below leaves the lock claimable by the submitter, which is
		 * what stops one being stranded. */
		if (!mgl_AcquireRenderLock(s))
		{
			backend->frame_active = FALSE;
			backend->has_scratch_color = FALSE;
			return s->result;
		}

		v3d_invalidate_caches();
		s->lastFrame = v3d_submit_render(s->rndStart, s->rndEnd);
		s->polling   = GL_TRUE;

		/* Hand the release to the submitter: it polls BFC/RFC off its tick and
		 * unlocks the moment the render ends, so this task's own library calls
		 * before its next GL call never meet a lock it does not own. */
		if (s->pollSig != -1)
			Signal(s->task, 1L << s->pollSig);

		backend->render_pending = TRUE;
		context->BufRenderPending[context->BufNr] = GL_TRUE;
		context->BufRenderFrame[context->BufNr]   = s->lastFrame;
	}
	wr = v3d_wait_result_success;
	/* Blocks retired so far belong to this job -- see v3d_frame.h. */
	v3d_frame_render_submitted(&backend->frame);

	/* This pass is genuinely submitted now (the CL-buffer-overflow check
	 * above would have dropped it before reaching here) -- if it was an
	 * intermediate pass, its color output really is on its way
	 * into scratch_color_mem, so the NEXT gl_FramePresent's color LOAD
	 * should read it back instead of clearing/loading the real screen. */
	if (backend->doing_intermediate_pass)
		backend->has_scratch_color = TRUE;

	backend->build_slot = 1 - backend->build_slot;
	{ extern v3d_u32 g_v3d_cl_generation; g_v3d_cl_generation++; }

	/* No lock is outstanding on this task: the submit task holds one only
	 * around the render it is running now. */
	backend->frame_active = FALSE;
	return wr;
}

/*
 * Scissored clear. Real GL confines glClear to the scissor box whenever
 * GL_SCISSOR_TEST is on. This hardware's TLB clear (ClearTileBuffers,
 * gl_FramePresent) is all-or-nothing across every tile, so a sub-rect clear
 * cannot use it at all. MESA hits the same wall and solves it the same way:
 * v3d_clear takes the TLB path only when the clear covers the whole render
 * area, and otherwise falls back to drawing (u_blitter).
 *
 * Drawing it as a quad has a second benefit that matters more here. A quad
 * is ordered in the command stream like any other primitive, so a scissored
 * mid-frame clear needs NO pass split -- unlike the full-screen case, which
 * does (see GLClear below). An application that clears a small scissored
 * view several times per frame would otherwise pay a whole extra render
 * pass for every one of those clears.
 *
 * Confinement itself is free: the per-draw ClipWindow (gl_EmitPrimitiveV3D,
 * draw.c) is already viewport-intersect-scissor. The viewport is temporarily
 * set to the full drawable so that intersection collapses to exactly the
 * scissor rect -- glClear is confined by the scissor ALONE in real GL, never
 * by the viewport, and without this a viewport smaller than the scissor would
 * under-clear.
 *
 * The depth range is forced back to its default for the quad so the clear
 * depth maps to NDC by a plain 2d-1, rather than having to invert whatever
 * glDepthRange the application last set -- a collapsed range would divide by
 * zero.
 */
static void gl_ClearViaQuad(GLcontext context, GLbitfield mask)
{
	V3DContext* backend = &context->backend;
	GLboolean do_color = (mask & GL_COLOR_BUFFER_BIT) ? GL_TRUE : GL_FALSE;
	GLboolean do_depth = (mask & GL_DEPTH_BUFFER_BIT) ? GL_TRUE : GL_FALSE;

	/* Saved state -- everything this function disturbs, restored below. */
	GLfloat   s_ax = context->ax, s_ay = context->ay;
	GLfloat   s_sx = context->sx, s_sy = context->sy;
	GLfloat   s_sz = context->sz, s_az = context->az;
	GLuint    s_clipflags = context->ClipFlags;
	GLuint    s_matrixmode = context->CurrentMatrixMode;
	MGLColor  s_color = context->CurrentColor;
	GLboolean s_updatecolor = context->UpdateCurrentColor;
	GLboolean s_depthtest = context->DepthTest_State;
	GLboolean s_depthmask = context->DepthMask;
	GLboolean s_blend = context->Blend_State;
	GLboolean s_alpha = context->AlphaTest_State;
	GLboolean s_fog = context->Fog_State;
	GLboolean s_cull = context->CullFace_State;
	GLboolean s_lighting = context->Lighting_State;
	GLboolean s_tex[MAX_TEXUNIT];
	GLboolean s_cr = context->ColorMaskR, s_cg = context->ColorMaskG;
	GLboolean s_cb = context->ColorMaskB, s_ca = context->ColorMaskA;
	v3d_u32   s_zmode = backend->zmode;
	GLuint    cc = context->ClearColor;
	GLfloat   z;
	GLfloat   qx0, qx1, qy0, qy1;
	int       i;

	for (i = 0; i < MAX_TEXUNIT; i++)
	{
		s_tex[i] = context->Texture2D_State[i];
		context->Texture2D_State[i] = GL_FALSE;
	}

	GLMatrixMode(context, GL_PROJECTION);
	GLPushMatrix(context);
	GLLoadIdentity(context);
	GLMatrixMode(context, GL_MODELVIEW);
	GLPushMatrix(context);
	GLLoadIdentity(context);

	/* Full-drawable viewport, so ClipWindow collapses to the scissor rect. */
	GLViewport(context, 0, 0, (GLsizei)backend->width, (GLsizei)backend->height);
	context->sz = 0.5f;
	context->az = 0.5f;

	MGLSetState(context, GL_BLEND, GL_FALSE);
	MGLSetState(context, GL_ALPHA_TEST, GL_FALSE);
	MGLSetState(context, GL_FOG, GL_FALSE);
	MGLSetState(context, GL_CULL_FACE, GL_FALSE);
	/* Lighting off for the quad, for the same reason fog is: the clear colour
	 * must arrive at the framebuffer exactly as glClearColor set it. The quad's
	 * four vertices carry no normal of their own, so a lit clear would shade
	 * them with whatever current normal the application last left behind and
	 * clear the screen to a darkened, orientation-dependent colour. */
	MGLSetState(context, GL_LIGHTING, GL_FALSE);

	/* Each bit writes only its own buffer: a colour-only clear must leave
	 * depth untouched, and a depth-only clear must leave colour untouched. */
	MGLSetState(context, GL_DEPTH_TEST, do_depth);
	GLDepthMask(context, do_depth);
	if (do_depth)
	{
		/* ALWAYS: the quad must write the clear depth over every pixel of
		 * the rect, whatever depth is already there. */
		GLDepthFunc(context, GL_ALWAYS);
	}

	/* The application's glColorMask applies to a clear too (GL 1.1 4.2.2), so
	 * AND it in rather than forcing all four channels on: do_color gates whether
	 * colour is written at all, the saved mask picks which channels within that.
	 * draw.c turns this into a real per-draw colour mask, which is the whole
	 * reason a masked clear is routed here instead of to the TLB clear. */
	GLColorMask(context,
	            (GLboolean)(do_color && s_cr), (GLboolean)(do_color && s_cg),
	            (GLboolean)(do_color && s_cb), (GLboolean)(do_color && s_ca));

	GLColor4f(context,
	          (GLfloat)((cc >> 16) & 0xFF) * (1.0f / 255.0f),
	          (GLfloat)((cc >>  8) & 0xFF) * (1.0f / 255.0f),
	          (GLfloat)( cc        & 0xFF) * (1.0f / 255.0f),
	          (GLfloat)((cc >> 24) & 0xFF) * (1.0f / 255.0f));

	z = do_depth ? (GLfloat)(context->ClearDepth * 2.0 - 1.0) : 0.0f;

	/* Size the quad to the scissor rect rather than drawing a full-screen
	 * one and leaning on ClipWindow to cut it down. ClipWindow still confines
	 * it, so this is belt-and-braces for coverage -- the reason is DEPTH: a
	 * full-screen primitive is exactly where the rasteriser's depth
	 * plane-equation setup would lose precision, since the gradient is fitted
	 * across the whole drawable to represent a constant. The viewport is
	 * already forced to the full drawable above, so screen-to-NDC here is a
	 * plain linear map with no matrix involved. Note scissor_y is TOP-origin
	 * (GLScissor converts), hence qy1 being the top edge. */
	if (backend->scissor_enable)
	{
		qx0 = 2.0f * (float)backend->scissor_x / (float)backend->width - 1.0f;
		qx1 = 2.0f * (float)(backend->scissor_x + backend->scissor_w) / (float)backend->width - 1.0f;
		qy1 = 1.0f - 2.0f * (float)backend->scissor_y / (float)backend->height;
		qy0 = 1.0f - 2.0f * (float)(backend->scissor_y + backend->scissor_h) / (float)backend->height;
	}
	else
	{
		qx0 = -1.0f; qx1 = 1.0f; qy0 = -1.0f; qy1 = 1.0f;
	}

	/* No early-Z flag is set by hand here. A depth clear draws with
	 * dtf = ALWAYS, which the early-Z direction mapping turns into
	 * V3D_EZ_DISABLED for the frame under the ordinary rule -- so the general
	 * mechanism covers this, and only for frames that really contain such a
	 * clear. See ez_state's comment (v3d_context.h). */

	GLBegin(context, GL_QUADS);
		GLVertex4f(context, qx0, qy0, z, 1.0f);
		GLVertex4f(context, qx1, qy0, z, 1.0f);
		GLVertex4f(context, qx1, qy1, z, 1.0f);
		GLVertex4f(context, qx0, qy1, z, 1.0f);
	GLEnd(context);

	/* --- restore --- */
	GLMatrixMode(context, GL_MODELVIEW);
	GLPopMatrix(context);
	GLMatrixMode(context, GL_PROJECTION);
	GLPopMatrix(context);
	GLMatrixMode(context, (GLenum)s_matrixmode);

	for (i = 0; i < MAX_TEXUNIT; i++)
		context->Texture2D_State[i] = s_tex[i];

	MGLSetState(context, GL_BLEND, s_blend);
	MGLSetState(context, GL_ALPHA_TEST, s_alpha);
	MGLSetState(context, GL_FOG, s_fog);
	MGLSetState(context, GL_CULL_FACE, s_cull);
	MGLSetState(context, GL_LIGHTING, s_lighting);
	/* zmode first: restoring GL_DEPTH_TEST recomputes depth_ez_dir from it,
	 * and with the quad's ALWAYS still in place early-Z would stay disabled
	 * until the application next called glDepthFunc. */
	backend->zmode = s_zmode;
	MGLSetState(context, GL_DEPTH_TEST, s_depthtest);
	GLDepthMask(context, s_depthmask);
	GLColorMask(context, s_cr, s_cg, s_cb, s_ca);

	context->CurrentColor = s_color;
	context->UpdateCurrentColor = s_updatecolor;
	context->ax = s_ax; context->ay = s_ay;
	context->sx = s_sx; context->sy = s_sy;
	context->sz = s_sz; context->az = s_az;
	context->ClipFlags = s_clipflags;
}

void GLClear(GLcontext context, GLbitfield mask)
{
	V3DContext* backend = &context->backend;

	GLboolean masked_color = GL_FALSE;

	if (!(mask & (GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT)))
		return;

	/*
	 * glDepthMask and glColorMask apply to a CLEAR as well as to a draw
	 * (GL 1.1 4.2.2), and the TLB clear cannot express either: it writes whole
	 * tiles, every channel. Decide here what the hardware clear can still do.
	 *
	 * A buffer masked off entirely is simply not cleared, so its bit is
	 * dropped. A PARTIALLY masked colour buffer has to go through the quad
	 * path instead, which draws through the normal pipeline and so picks up
	 * draw.c's real per-draw colour mask.
	 *
	 * The full-mask case -- every channel on, depth writes on -- is what every
	 * game actually does, and it still takes the TLB clear untouched.
	 */
	if ((mask & GL_DEPTH_BUFFER_BIT) && !context->DepthMask)
		mask &= ~GL_DEPTH_BUFFER_BIT;

	if (mask & GL_COLOR_BUFFER_BIT)
	{
		int chans = (context->ColorMaskR ? 1 : 0) + (context->ColorMaskG ? 1 : 0)
		          + (context->ColorMaskB ? 1 : 0) + (context->ColorMaskA ? 1 : 0);

		if (chans == 0)
			mask &= ~GL_COLOR_BUFFER_BIT;
		else if (chans < 4)
			masked_color = GL_TRUE;
	}

	/* Every buffer named is masked off, so there is nothing to clear. */
	if (!(mask & (GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT)))
		return;

	/* Scissored clear: anything short of the whole drawable cannot use the
	 * TLB clear (it is per-tile, all-or-nothing), so hand it to the quad
	 * path -- which also spares it the pass split below. See
	 * gl_ClearViaQuad's own comment. A partially masked colour clear goes the
	 * same way and for the same reason: the TLB clear cannot do it either. */
	if (masked_color ||
	    (backend->scissor_enable &&
	    (backend->scissor_x > 0 || backend->scissor_y > 0 ||
	     (ULONG)(backend->scissor_x + backend->scissor_w) < (ULONG)backend->width ||
	     (ULONG)(backend->scissor_y + backend->scissor_h) < (ULONG)backend->height)))
	{
		/* A pass must exist to draw into -- ordinarily one already does,
		 * but a scissored clear as a frame's very first GL call has none. */
		gl_FrameBegin(context);
		gl_ClearViaQuad(context, mask);
		return;
	}

	/* Mid-frame clear: the hardware executes a clear at TILE LOAD time, so
	 * folding one into a pass that already holds geometry applies it
	 * retroactively -- BEFORE that geometry instead of after it. Both bits
	 * are observably wrong that way: a depth reset never happens (geometry
	 * drawn after the clear still tests against the depths written before
	 * it), and pre-clear colour survives where the app asked for it to be
	 * wiped. Split the pass instead, so the clear belongs only to what
	 * follows it.
	 *
	 * Reuses force_new_pass wholesale rather than adding a second
	 * mechanism. That path already finalizes the in-progress pass into
	 * scratch_color_mem and composites it back on the next pass's tile
	 * load, which is exactly what a split needs on a single-buffered
	 * screen -- storing an early-finalized pass straight into the real,
	 * already-visible screen flickers (see force_new_pass's own comment,
	 * v3d_context.h). Setting the flag when it is already set is harmless:
	 * gl_FrameBegin acts on it once and clears it.
	 *
	 * draw_state_configured is the "this pass already holds geometry"
	 * test -- gl_EnsureDrawState (draw.c) sets it on a pass's first draw
	 * call, gl_FrameBegin resets it. Without that guard an app issuing
	 * glClear(GL_COLOR_BUFFER_BIT) and glClear(GL_DEPTH_BUFFER_BIT) as two
	 * separate calls at the top of a frame would split between them and
	 * pay for a whole empty pass that binned and stored nothing. */
	if (backend->frame_active && backend->draw_state_configured)
		backend->force_new_pass = TRUE;

	gl_FrameBegin(context);

	/* A split leaves the finalized pass's colour in scratch_color_mem for
	 * the next tile load to composite back (has_scratch_color). When the
	 * clear that CAUSED the split is a colour clear, that composite is
	 * pointless -- the load would read the scratch back only for the clear
	 * to overwrite every pixel of it -- so drop it and let the clear
	 * stand. Deliberately not the same case as gl_FramePresent's
	 * `if (has_scratch_color) clearColor = FALSE`, where the later colour
	 * clear comes from an UNRELATED view and the scratch must win (see that
	 * comment): splitting is what keeps those two apart, because each clear
	 * gets its own pass and can no longer reach back into one it never
	 * belonged to. */
	if ((mask & GL_COLOR_BUFFER_BIT) && backend->has_scratch_color)
		backend->has_scratch_color = FALSE;

	/* Snapshot NOW, not at gl_FramePresent time -- see the comment on
	 * clear_color_value/clear_depth_value in v3d_context.h. Matches
	 * MESA's v3d_clear/v3d_tlb_clear (v3dx_draw.c), which packs the
	 * clear color into the job's own state immediately rather than
	 * re-reading some later "current" value. */
	if (mask & GL_COLOR_BUFFER_BIT)
	{
		backend->pending_clear_color = TRUE;
		backend->clear_color_value = context->ClearColor;
	}
	if (mask & GL_DEPTH_BUFFER_BIT)
	{
		backend->pending_clear_depth = TRUE;
		backend->clear_depth_value = (float)context->ClearDepth;
	}
}

void MGLLockMode(GLcontext context, GLenum lockMode)
{
#ifdef AUTOMATIC_LOCKING_ENABLE
	context->LockMode = lockMode;
#endif
}

/* Every MGLLockBack refusal answers the same way: the geometry, which is true
 * whether or not an address exists, and an explicitly empty address so a caller
 * that ignores the return value cannot mistake a stale pointer for a buffer. */
static void lock_refuse(GLcontext context, MGLLockInfo *info)
{
	if (info)
	{
		info->width = context->backend.width;
		info->height = context->backend.height;
		info->depth = 32;
		info->pixel_format = 0;
		info->base_address = NULL;
		info->pitch = 0;
	}
}

GLboolean MGLLockBack(GLcontext context, MGLLockInfo *info)
{
	if (!context->v3dWindow && context->NumBuffers >= 2)
	{
		/* Double buffering: vmembase is the buffer ChangeScreenBuffer just
		 * put on display, and no lock is held once mglSwitchDisplay returns
		 * -- there is no valid back-buffer address to hand out. Refuse
		 * rather than let the caller write into the visible buffer. */
		lock_refuse(context, info);
		return GL_FALSE;
	}

	/* THE ADDRESS IS ONLY VALID INSIDE AN AMIGAOS BITMAP LOCK, so this takes
	 * one of its own and keeps it until MGLUnlockDisplay. The submit task's
	 * lock is its own and lasts one render, so an address handed out of that
	 * one would die when the render finished.
	 *
	 * Any frame in flight is collected first: the GPU must not be writing the
	 * bitmap the caller is about to touch. From here the caller owns the lock,
	 * and CyberGraphX asks for it to be held briefly with no library call made
	 * meanwhile. */
	MGLFlushPendingRender(context);

	if (context->bitmapLock)
	{
		/* Locked already and never unlocked -- refuse rather than drop a
		 * second handle on top of the first. */
		lock_refuse(context, info);
		return GL_FALSE;
	}

	context->bitmapLock = LockBitMapTags(
		context->v3dBitMap ? context->v3dBitMap
		                   : context->v3dScreen->RastPort.BitMap,
		LBMI_BYTESPERROW, (ULONG)&context->bprow,
		LBMI_BASEADDRESS, (ULONG)&context->vmembase,
		TAG_DONE);

	if (!context->bitmapLock || !context->vmembase)
	{
		if (context->bitmapLock)
		{
			UnLockBitMap(context->bitmapLock);
			context->bitmapLock = NULL;
		}
		lock_refuse(context, info);
		return GL_FALSE;
	}

	/* No hardware lock primitive exists -- see this file's header comment.
	 * Set only on the success path: a refused lock must not leave the context
	 * marked as locked. */
	context->v3dLocked = GL_TRUE;

	if (info)
	{
		info->width = context->backend.width;
		info->height = context->backend.height;
		info->depth = 32;
		info->pixel_format = 0; /* RGBA8, always -- V3D has one fixed format */
		info->base_address = (void*)context->vmembase;
		info->pitch = context->bprow;
	}

	return GL_TRUE;
}

GLboolean MGLLockDisplay(GLcontext context)
{
	context->v3dLocked = GL_TRUE;
	return GL_TRUE;
}

void MGLUnlockDisplay(GLcontext context)
{
	/* Releases whatever MGLLockBack took, if anything. MGLSwitchDisplay calls
	 * this before it presents, so a caller that locked and forgot still cannot
	 * hold the bitmap across a frame. */
	if (context->bitmapLock)
	{
		UnLockBitMap(context->bitmapLock);
		context->bitmapLock = NULL;
	}
	context->v3dLocked = GL_FALSE;
}

/*
 * Readback source for glReadPixels and glCopyTex(Sub)Image2D (others.c,
 * texture.c).
 *
 * GL's commands take effect in the order issued, so a read must see every
 * pixel drawn before it, including the frame still being built. On this tile
 * renderer those draws exist only as a binning list until a pass renders
 * them, so the read finishes the pass into scratch_color_mem -- the same pass
 * split a mid-frame glClear uses (gl_FrameBegin's force_new_pass branch). The
 * screen is not written, so nothing flickers; the pass that follows loads the
 * scratch colour and the stored depth and drawing simply continues on top.
 * This is Mesa's behaviour on the same hardware (a PIPE_MAP_READ flushes the
 * job writing the buffer and waits; the next job loads colour and depth).
 *
 * THE CPU ONLY EVER READS MEMORY WRAPPED BY ITS OWN CachePreDMA/CachePostDMA.
 * The exec rule for a device that WRITES memory: clear the caches with
 * CachePreDMA before the write, flush them again with
 * CachePostDMA after it. Normal rendering needs neither -- nothing on the CPU
 * reads the screen -- so the pair lives here, around a pass this function
 * runs itself, and every read comes from that pass's scratch output:
 *   - frame in progress: the split pass renders it into scratch;
 *   - no frame in progress (after a swap, before any frame): a pass of its
 *     own that only loads the render target and stores it into scratch, and
 *     is discarded again by MGLReadbackEnd -- the next swap does no extra
 *     work.
 * A read straight from the render target after a swap can return 64-byte
 * blocks of the previous frame, so reading the render target directly is only
 * the fallback below.
 *
 * On return *base points at the top row of a width*height framebuffer in the
 * render store's layout (bytes B,G,R,A per pixel, rows top-down, *stride
 * bytes per row). MGLReadbackEnd must always be called afterwards. A non-NULL
 * *lock means the fallback path, and no library call may happen before
 * MGLReadbackEnd (cybergraphics: the address is only valid inside the lock).
 * Returns GL_FALSE, with MGLReadbackEnd still required, if nothing could be
 * read.
 *
 * Fallback: if scratch cannot be allocated or the pass was dropped, the
 * render target is read directly.
 */
static GLboolean s_readback_own_pass = GL_FALSE;

GLboolean MGLReadbackBegin(GLcontext context, UBYTE **base, ULONG *stride, APTR *lock)
{
	V3DContext* backend = &context->backend;
	struct BitMap *bm;
	ULONG bprow = 0, addr = 0;

	*base = NULL;
	*stride = 0;
	*lock = NULL;
	s_readback_own_pass = GL_FALSE;

	if (v3d_backend_alloc_scratch_color(&context->device, backend) == 0)
	{
		ULONG len;

		if (!backend->frame_active)
		{
			/* Start a pass to run the readback's own. gl_FrameBegin first
			 * waits for any render still running (the swap's, pipelined) --
			 * the render target must be complete before it is loaded. Its
			 * depth load is not the application relying on depth persisting
			 * across frames (PassContinuesSplit, context.h). */
			gl_FrameBegin(context);
			context->PassContinuesSplit = GL_TRUE;
			s_readback_own_pass = GL_TRUE;
		}

		len = backend->scratch_stride * (ULONG)backend->height;
		CachePreDMA(backend->scratch_color_mem.hostptr, &len, 0);

		backend->force_new_pass = TRUE;
		gl_FrameBegin(context);          /* the pass into scratch, and its wait */

		len = backend->scratch_stride * (ULONG)backend->height;
		CachePostDMA(backend->scratch_color_mem.hostptr, &len, 0);

		if (backend->has_scratch_color)
		{
			*base = (UBYTE *)backend->scratch_color_mem.hostptr;
			*stride = backend->scratch_stride;
			return GL_TRUE;
		}
	}

	/* Fallback: the render target, read directly. Waits for a render still
	 * running and releases the lock it holds first. Same bitmap choice as
	 * gl_FramePresent, except that double buffering reads the buffer on
	 * display. */
	MGLFlushPendingRender(context);

	/* v3dBitMap, not v3dWindow -- the same test as gl_FramePresent's own
	 * acquire point. An adopted-bitmap context has a render target and no
	 * window, and would otherwise land on a NULL v3dScreen here. */
	if (context->v3dBitMap)
		bm = context->v3dBitMap;
	else if (context->NumBuffers >= 2)
		bm = context->Buffers[context->ShownNr]->sb_BitMap;
	else
		bm = context->v3dScreen->RastPort.BitMap;

	*lock = LockBitMapTags(bm,
		LBMI_BYTESPERROW, (ULONG)&bprow,
		LBMI_BASEADDRESS, (ULONG)&addr,
		TAG_DONE);
	if (!*lock)
		return GL_FALSE;

	*base = (UBYTE *)addr;
	*stride = bprow;
	return GL_TRUE;
}

void MGLReadbackEnd(GLcontext context, APTR lock)
{
	if (lock)
		UnLockBitMap(lock);

	/* Discard the pass MGLReadbackBegin started for itself: it holds no
	 * draws, only the scratch copy just read. Same discard as a dropped
	 * frame (gl_FramePresent's frame_corrupted path). The next GL call starts
	 * a fresh pass that loads the render target as usual. */
	if (s_readback_own_pass)
	{
		context->backend.frame_active = FALSE;
		context->backend.has_scratch_color = FALSE;
		s_readback_own_pass = GL_FALSE;
	}
}

/* Enabled, a single-buffered fullscreen frame waits for the display's next top
 * of frame before it submits the render that writes the visible bitmap;
 * disabled, nothing waits. Off by default, the context block being allocated
 * MEMF_CLEAR.
 *
 * IT DOES NOTHING WITH TWO BUFFERS OR MORE, where the flip already waits for a
 * blank -- honouring both would sync twice per frame. Nor in a window, which is
 * presented with a blit. See mgl_ResolveSyncWait. */
void MGLEnableSync(GLcontext context, GLboolean enable)
{
	context->DoSync = enable;
	mgl_ResolveSyncWait(context);
}

static __attribute__((noinline)) void mgl_ImmediateFlip(GLcontext context, int show, int next);
static __attribute__((noinline)) void mgl_FlipBehind(GLcontext context, GLboolean submitted);
static void mgl_HvsRegained(GLcontext context);

void MGLSwitchDisplay(GLcontext context)
{
	v3d_wait_result wr;

	MGLUnlockDisplay(context);

	/*
	 * The real "present" trigger: gl_FramePresent finalizes whatever
	 * GLClear/draw.c accumulated into the binning list since gl_FrameBegin
	 * and actually submits.
	 */
	wr = gl_FramePresent(context);
	if (wr != v3d_wait_result_success)
		D(("MGLSwitchDisplay: frame present failed, result=%ld\n", (LONG)wr));

	if (!context->v3dBitMap)
	{
		if (context->NumBuffers >= 2)
		{
			/* Double buffering with vsync -- see vid_OpenDisplay's own
			 * comment. gl_FramePresent submitted this frame's render into
			 * the back buffer Buffers[BufNr] without waiting; wait for it
			 * here and release its lock (MGLFlushPendingRender) BEFORE the
			 * flip -- a buffer must never be shown while the GPU still
			 * writes into it, and a lock held across ChangeScreenBuffer
			 * shows nothing at all. This gives up frame pipelining in this
			 * mode, which the refresh-locked flip below would cap anyway.
			 *
			 * Flip only when this call really submitted a render:
			 * gl_FramePresent also returns success when nothing was drawn
			 * since the last swap, and flipping then would show the frame
			 * from two swaps back. render_pending is TRUE here only after a
			 * real submit -- every earlier render was already waited for,
			 * by gl_FrameBegin or by the previous swap.
			 *
			 * One ChangeScreenBuffer call, no retry loop. The call is
			 * ASYNCHRONOUS: with a reply port it returns once the swap is
			 * asked for and posts the SafeMessage when the displaced buffer is
			 * off display, which the next frame collects before it submits.
			 * With a NULL port there is no message and the swap is whatever
			 * Intuition makes it.
			 *
			 * FALSE means INTUITION REFUSED -- it will not swap buffers while
			 * menus or gadgets are active -- not that an earlier flip is still
			 * running. So retrying in a loop would spin for as long as a menu
			 * is open. BufNr stays put instead: that buffer was never shown,
			 * so the next frame can render into it again. */
			GLboolean submitted = context->BufRenderPending[context->BufNr];

			/* Lost the plane, or never found one at open: both leave
			 * ImmediateFlip off while this config still wants it, so one probe
			 * covers both. Throttled -- 24 bridge reads is cheap at 60 fps and
			 * not at 1000. */
			if (!context->ImmediateFlip && !context->DoSync
			    && (++context->hvsProbe & 15) == 0)
				mgl_HvsRegained(context);

			if (context->FlipBehind)
			{
				mgl_FlipBehind(context, submitted);
				return;
			}

			MGLFlushPendingRender(context);

			if (submitted && context->ImmediateFlip)
				mgl_ImmediateFlip(context, context->BufNr,
				                  (context->BufNr + 1 < context->NumBuffers)
				                  ? context->BufNr + 1 : 0);

			if (submitted && !context->ImmediateFlip)
			{
				context->Buffers[context->BufNr]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort =
					context->dbufPort;
				if (ChangeScreenBuffer(context->v3dScreen, context->Buffers[context->BufNr]))
				{
					if (context->dbufPort)
						context->flipsOut++;

					/* The buffer just asked for is the one that will be on display;
					 * the next frame renders into the one after it. A compare, not a
					 * modulo: 68k has no cheap divide. */
					context->ShownNr = context->BufNr;
					context->BufNr++;
					if (context->BufNr >= context->NumBuffers)
						context->BufNr = 0;

					/* The next frame's CL bakes this address in, so it has to name
					 * the buffer that is now the BACK one -- otherwise it names the
					 * one on display and mgl_AcquireRenderLock refuses the frame.
					 * Straight from the cache vid_OpenDisplay filled, rather than a
					 * lock per flip: the addresses do not change once each buffer
					 * has been displayed. */
					context->vmembase = context->BufVmembase[context->BufNr];
					context->bprow    = context->BufBprow[context->BufNr];
				}
			}
		}

		/* Fullscreen, single-buffer (default): already drawing directly
		 * into the visible screen bitmap (see this file's header
		 * comment) -- nothing to blit. */
		return;
	}

	/* The bitmap lock deliberately stays held after gl_FramePresent returns,
	 * released only by the next MGLFlushPendingRender call -- fine for
	 * fullscreen (nothing else touches the screen bitmap before then), but
	 * ClipBlit right below is a real graphics.library call against THIS SAME
	 * v3dBitMap, every single frame, unconditionally -- exactly the "DON'T
	 * use any library calls while the bitmap is locked" CGX rule (see
	 * vid_OpenDisplay's header comment). This one doesn't block forever:
	 * ClipBlit against a locked bitmap silently fails to show anything, which
	 * reads as a permanently blank window instead of a hang. Flushing here
	 * waits for THIS frame's own render (not just the previous frame's,
	 * unlike fullscreen's deferred pattern) and releases the lock before
	 * ClipBlit runs -- windowed mode loses the cross-frame pipelining overlap
	 * for its own present step, but fullscreen (which never reaches this
	 * line) keeps the full benefit. */
	MGLFlushPendingRender(context);

	/* MGLCreateContextFromBitMap: the host owns the target and presents it
	 * itself, so the frame is finished and that is all. Blitting would be
	 * wrong even if there were somewhere to send it -- v3dWindow is NULL for
	 * these contexts, so the ClipBlit below would dereference it.
	 *
	 * This is the whole point of the entry point. A program compositing our
	 * output alongside another renderer cannot use the window form, because two
	 * libraries blitting into one window is last-writer-wins. Here nobody
	 * competes. */
	if (context->ExternalBitMap)
		return;

	/* Windowed mode: the original's ClipBlit, with two corrections.
	 *
	 * NEVER WIDER THAN THE RENDER TARGET. The size used to be the window's
	 * CURRENT inner area, while the off-screen bitmap keeps the size it had
	 * at create (MGLResizeContext leaves window contexts alone). A window
	 * the user or the program enlarged made ClipBlit read past the bitmap
	 * into whatever memory follows it. Clamped to the context's own size,
	 * the area beyond it is simply left to the window.
	 *
	 * A GIMMEZEROZERO WINDOW'S RastPort IS ALREADY THE INNER AREA, so its
	 * origin is (0,0); the border offsets put the picture down and to the
	 * right and cut its far edges off. */
	{
		struct Window *win = context->v3dWindow;
		LONG dx, dy, w, h;

		if (win->Flags & WFLG_GIMMEZEROZERO)
		{
			dx = 0;
			dy = 0;
		}
		else
		{
			dx = win->BorderLeft;
			dy = win->BorderTop;
		}
		w = win->Width  - win->BorderLeft - win->BorderRight;
		h = win->Height - win->BorderTop  - win->BorderBottom;
		if (w > (LONG)context->backend.width)
			w = (LONG)context->backend.width;
		if (h > (LONG)context->backend.height)
			h = (LONG)context->backend.height;
		if (w > 0 && h > 0)
			ClipBlit(context->v3dRastPort, 0, 0, win->RPort, dx, dy, w, h, 0xC0);
	}
}



/* Multitexture buffer: */

extern void FreeMtex();
extern GLboolean AllocMtex(int size);


GLboolean MGLInitContext(GLcontext context)
{
	int i;

	context->CurrentPrimitive   = GL_BASE;
	context->CurrentError       = GL_NO_ERROR;

	D(("MGLInitContext: enter\n"));

	context->WBuffer	    = malloc(64*g_req.vertexBufferSize);
	if (!context->WBuffer)
	{
		E(("MGLInitContext: WBuffer malloc failed (%ld bytes)\n", (LONG)(64*g_req.vertexBufferSize)));
		return GL_FALSE;
	}

	context->ElementIndex	    = malloc(sizeof(GLuint)*(g_req.vertexBufferSize));
	if (!context->ElementIndex)
	{
		E(("MGLInitContext: ElementIndex malloc failed\n"));
		return GL_FALSE;
	}

	context->ElementTexS	    = malloc(sizeof(GLfloat)*(g_req.vertexBufferSize));
	if (!context->ElementTexS)
	{
		E(("MGLInitContext: ElementTexS malloc failed\n"));
		return GL_FALSE;
	}

	context->ElementTexT	    = malloc(sizeof(GLfloat)*(g_req.vertexBufferSize));
	if (!context->ElementTexT)
	{
		E(("MGLInitContext: ElementTexT malloc failed\n"));
		return GL_FALSE;
	}

	context->VertexBuffer       = malloc(sizeof(MGLVertex)*g_req.vertexBufferSize);
	if (!context->VertexBuffer)
	{
		E(("MGLInitContext: VertexBuffer malloc failed\n"));
		return GL_FALSE;
	}

	/* The vertex numbers the draw functions index this buffer with, one per
	 * slot (draw.c, s_seq). */
	{
		extern GLboolean d_AllocSeq(int size);

		if (!d_AllocSeq(g_req.vertexBufferSize))
		{
			E(("MGLInitContext: vertex number table malloc failed\n"));
			return GL_FALSE;
		}
	}

	context->NormalBuffer       = malloc(sizeof(MGLNormal)*g_req.vertexBufferSize);
	if (!context->NormalBuffer)
	{
		E(("MGLInitContext: NormalBuffer malloc failed\n"));
		return GL_FALSE;
	}

	context->VertexBufferSize   = (GLuint)g_req.vertexBufferSize;
	context->VertexBufferPointer = 0;
	context->VBRealW            = GL_FALSE;

	if(!AllocMtex(g_req.mtBufferSize))
	{
		E(("MGLInitContext: AllocMtex failed\n"));
		return GL_FALSE;
	}
	D(("MGLInitContext: buffers + AllocMtex OK\n"));

	context->NormalBufferPointer = 0;

	/*
	 * (0,0,1), which is GL's specified default current normal. A zero vector
	 * would not be a direction at all.
	 *
	 * Slot 0 is the normal a vertex gets when no glNormal3f has been issued:
	 * GLNormal3f pushes at a pre-incremented index so it never writes slot 0,
	 * and GLBegin's carry only fills it once some normal has been set. An
	 * application that never sets one therefore draws its whole scene with
	 * slot 0.
	 *
	 * A zero there would not be harmless even though this port has no lighting,
	 * because the normal's other reader is sphere-map texgen (draw.c's
	 * v_GenTexCoords, which transforms it through InvRot). A zero normal makes
	 * the reflection vector degenerate, so a reflected environment map lands at
	 * an arbitrary horizontal offset instead of beneath its light source.
	 *
	 * Bounded: only an application that uses texgen WITHOUT ever calling
	 * glNormal3f can observe this. In practice glquake, quake2, ioq3 and
	 * dethrace use no texgen at all, and h2 sets a normal wherever it does.
	 */
	context->NormalBuffer[0].x = 0.f;
	context->NormalBuffer[0].y = 0.f;
	context->NormalBuffer[0].z = 1.f;

	/* Second check, at the line whose product must not wrap. The setter is the
	 * only writer today; this is here so that stays true of any future one. */
	if (g_req.textureBufferSize < 1 || g_req.textureBufferSize > MGL_MAX_TEXTURE_NAMES)
		g_req.textureBufferSize = MGL_DEF_TEXTURE_NAMES;

	context->textureObjectCount = g_req.textureBufferSize;
	context->textureObjects     = malloc(sizeof(V3DTexture *) * g_req.textureBufferSize);
	context->GeneratedTextures  = malloc(sizeof(GLubyte) * g_req.textureBufferSize);

	if (!context->textureObjects || !context->GeneratedTextures)
	{
		E(("MGLInitContext: textureObjects/GeneratedTextures malloc failed\n"));
		return GL_FALSE;
	}

	/* Indicate unbound texture object(s): */

	context->CurrentBinding  = 0;
	context->VirtualBinding  = 0;
	context->ArrayTexBound	 = GL_FALSE; /* repeated by glEnd(); */

	context->ActiveTexture   = 0;
	context->VirtualTexUnits = 0;  /* disable multitex */

	for (i=0; i<g_req.textureBufferSize; i++)
	{
		context->textureObjects[i]	= NULL;
		context->GeneratedTextures[i]   = 0;
	}

	context->CurrentTexS = context->CurrentTexT = 0.0;
	context->CurrentTexQ = 1.0;
	context->CurrentTexQValid = GL_FALSE;

	context->PackAlign = context->UnpackAlign = 4;

	context->AlphaTest_State    = GL_FALSE;
	context->Blend_State        = GL_FALSE;
	context->TextureGenS_State  = GL_FALSE;
	context->TextureGenT_State  = GL_FALSE;
	context->Fog_State          = GL_FALSE;
	context->Scissor_State      = GL_FALSE;
	context->CullFace_State     = GL_FALSE;
	context->DepthTest_State    = GL_FALSE;
	context->PointSmooth_State  = GL_FALSE;
	context->Dither_State       = GL_TRUE;
	context->ZOffset_State      = GL_FALSE;
	context->PolygonOffsetFill_State = GL_FALSE;

	context->ColorMaskR = GL_TRUE;
	context->ColorMaskG = GL_TRUE;
	context->ColorMaskB = GL_TRUE;
	context->ColorMaskA = GL_TRUE;

	context->FogDirty           = GL_FALSE;
	context->FogStart           = 1.0;
	context->FogEnd             = 0.0;

	/* Lighting: the eight lights, the material, the light model and the folded
	 * products. In light.c so the reasoning behind the two defaults that are
	 * easy to get wrong sits next to the values -- see light_SetDefaults. */
	light_SetDefaults(context);

	for (i=0; i<MAX_TEXUNIT; i++)
	{
	    context->Texture2D_State[i]	= GL_FALSE;
	    context->TexEnv[i]		= GL_MODULATE;
	    /* GL_TEXTURE_ENV_COLOR's default, GL 1.1 table 6.15. Read only by
	     * GL_BLEND; at (0,0,0,0) that mode darkens towards black. */
	    context->TexEnvColor[i][0]	= 0.0f;
	    context->TexEnvColor[i][1]	= 0.0f;
	    context->TexEnvColor[i][2]	= 0.0f;
	    context->TexEnvColor[i][3]	= 0.0f;
	}


	context->CurTexEnv = 0;

	/* Latched at context creation: the mglChoose* setters must all be called
	 * before MGLCreateContext, so this is the request that produced this
	 * context even though vid_OpenDisplay may have downgraded it. */
	context->RequestedBuffers = (GLuint)g_req.numberOfBuffers;
	/* CurPolygonModeBack is given GL_FILL
	 * with CurPolygonMode below, not zeroed here. CloseWorkbench is NOT
	 * defaulted here either, and that is load-bearing: MGLCreateContext calls
	 * vid_OpenDisplay BEFORE this function, so defaulting it would wipe that
	 * function's capture of the mglProposeCloseDesktop request and the
	 * Workbench would never be reopened. MEMF_CLEAR already gives GL_FALSE to
	 * the FromWindow and FromBitMap paths, which open no display. */
	/* GL_TRUE, not the allocator's zero: this hardware is always
	 * perspective-correct, so TRUE is what an untouched context really is. */
	context->PerspectiveMapping_State = GL_TRUE;

	/* backend.fog_* -- matches fog.c's own field mapping. */
	context->backend.fog_start   = 1.0f;
	context->backend.fog_end     = 0.1f;
	context->backend.fog_density = 1.0f;
	/* GL's default fog colour is (0,0,0,0), so all four are zero -- fog_a
	 * written explicitly rather than left to the allocator, like the other
	 * three and like PolygonOffsetUnits below. */
	context->backend.fog_r = context->backend.fog_g = context->backend.fog_b = 0;
	context->backend.fog_a = 0;
	context->FogRange           = 1.0;

	/* Real OpenGL mandates GL_LESS as glDepthFunc's default even if the
	 * application never calls it. backend.zmode is set ONLY inside
	 * GLDepthFunc() itself (this file), so an application that never calls
	 * it would otherwise leave zmode at whatever this struct was allocated
	 * with -- 0, i.e. V3D_Z_NEVER (v3d_context.h) -- and
	 * gl_EmitCullBlendState's dtf calculation (draw.c) reads zmode, so every
	 * depth-tested fragment would fail its compare and nothing would reach
	 * the color buffer: a fully black screen. */
	context->backend.zmode = V3D_Z_LESS;

	context->CurrentCullFace    = GL_BACK;
	context->CurrentFrontFace   = GL_CCW;
	context->CurrentCullSign    = 1;

	/* Surgeon: the current-colour defaults and UpdateCurrentColor below
	 * (MiniGL source). */
	context->CurrentColor.r = 1.0;
	context->CurrentColor.g = 1.0;
	context->CurrentColor.b = 1.0;
	context->CurrentColor.a = 1.0;
	context->UpdateCurrentColor = GL_TRUE;

	context->ShadeModel         = GL_SMOOTH;
	context->DepthMask          = GL_TRUE;

	context->ClearDepth         = 1.0;

#ifdef AUTOMATIC_LOCKING_ENABLE
	context->LockMode = MGL_LOCK_MANUAL;
#endif

	context->NoMipMapping = g_req.noMipMapping;
	context->NoFallbackAlpha = g_req.noFallbackAlpha;

	context->Idle = NULL;
	context->MouseHandler = NULL;
	context->SpecialHandler = NULL;
	context->KeyHandler = NULL;

	/* GL's own blend-func defaults, matching what the backend's alpha modes
	 * already start at (v3d_context.c). These are only read by the state
	 * queries, and glBlendFuncSeparate early-outs on the mapped hardware
	 * factors -- so a program that opens a context and asks for GL_ONE/GL_ZERO
	 * never reaches the store, and zero here would have answered GL_ZERO for
	 * the source. GL_ZERO happens to be 0, so only the source needed a value,
	 * but both are written for the same reason PolygonOffsetUnits below is. */
	context->SrcAlpha = GL_ONE;
	context->DstAlpha = GL_ZERO;
	context->AlphaFellBack = GL_FALSE;

	context->WOne_Hint = GL_FALSE;
	/* Surgeon (MiniGL source). */
	context->FixpointTrans_Hint = GL_FALSE;

	context->ZOffset = 0.0;
	context->PolygonOffsetFactor = 0.0;
	/* Initialised explicitly rather than left to the allocator: GL's default
	 * is 0. See alpha_func (v3d_context.c) for what relying on zero-init
	 * costs when GL's default is not the zero value. */
	context->PolygonOffsetUnits = 0.0;

	context->PaletteData = malloc(4*256);
	context->PaletteSize = 0;
	context->PaletteFormat = 0;

	/* Joe Sera: CurPolygonMode/CurShadeModel/CurBlendSrc/CurBlendDst here and
	 * the CurUnpack* fields further down (MiniGL source). */
	context->CurPolygonMode      = GL_FILL ;
	context->CurPolygonModeBack  = GL_FILL ;
	context->CurShadeModel       = GL_SMOOTH ;
	context->CurBlendSrc         = GL_ONE ;
	context->CurBlendDst         = GL_ZERO ;
	/* context->backend.blend_srcmode/blend_dstmode (the REAL hardware-facing
	 * V3D_BLEND_FACTOR_* values gl_EmitCullBlendState actually reads) are a
	 * SEPARATE representation from CurBlendSrc/CurBlendDst above -- only ever
	 * written inside GLBlendFunc() (others.c). A program that calls
	 * glEnable(GL_BLEND) but never glBlendFunc() (legal GL) would otherwise
	 * leave these at their implicit zero-init value (V3D_BLEND_FACTOR_ZERO
	 * for both), silently CONTRADICTING the correct GL_ONE/GL_ZERO default
	 * just set above -- with the fixed-function hardware blend engaging
	 * (be=TRUE), a ZERO/ZERO config makes every blended pixel resolve to pure
	 * black (src*0 + dst*0) instead of real GL's documented default (blending
	 * enabled with no glBlendFunc call = src passes through unchanged,
	 * ONE/ZERO). Explicitly synced here to match. */
	context->backend.blend_srcmode = V3D_BLEND_FACTOR_ONE;
	context->backend.blend_dstmode = V3D_BLEND_FACTOR_ZERO;
	/* Same argument as above, applied to the separate-alpha and equation
	 * state: a program that enables GL_BLEND but never calls
	 * glBlendFuncSeparate/glBlendEquation must still get GL's documented
	 * defaults, not whatever zero-init left behind. GL's default is ONE/ZERO
	 * on both channels with GL_FUNC_ADD. */
	context->backend.blend_alpha_srcmode = V3D_BLEND_FACTOR_ONE;
	context->backend.blend_alpha_dstmode = V3D_BLEND_FACTOR_ZERO;
	context->backend.blend_color_equation = V3D_BLEND_MODE_ADD;
	context->backend.blend_alpha_equation = V3D_BLEND_MODE_ADD;
	context->backend.blend_nonadd_warned = 0;
	context->CurUnpackRowLength  = 0 ;
	context->CurUnpackSkipPixels = 0 ;
	context->CurUnpackSkipRows   = 0 ;
	context->PackRowLength       = 0;
	context->PackSkipPixels      = 0;
	context->PackSkipRows        = 0;
	context->PackSwapBytes       = GL_FALSE;
	context->PackLsbFirst        = GL_FALSE;
	context->PassContinuesSplit  = GL_FALSE;

	context->unused_5 = GL_FALSE ;
	context->unused_6 = GL_FALSE ;

	/* Vertex array stuff */
	context->ClientState        = 0;

	/* Surgeon: the vertex-array pipeline flag and the ArrayPointer defaults
	 * below (MiniGL source). */
	context->VertexArrayPipeline  = GL_TRUE;

	/* Corrected MGLVertex_t field paths -- `.color` is top-level, `.v.u0`/
	 * `.v.v0` (see this file's header comment). These defaults only matter
	 * if GLDrawArrays/GLDrawElements are ever called with the corresponding
	 * GLCS_* client-state bit NOT enabled (not real GL usage, but harmless
	 * to default sensibly rather than leave pointing at garbage) -- the real
	 * GLVertexPointer/GLColorPointer/GLTexCoordPointer overwrite all of this
	 * the moment an app actually calls them. w_buffer/w_off (Warp3D
	 * hardware-array-pointer-only fields) are gone -- see MGLAPointer's own
	 * comment (context.h) for why; colormode and the sizes have real
	 * V3D-native defaults (MGLAColorMode, texcoordsize/vertexsize) instead
	 * of the original's Warp3D colormode/vertexmode enums. */
	context->ArrayPointer.colors = (UBYTE *)&context->VertexBuffer->color;
	context->ArrayPointer.colorstride = sizeof(MGLVertex);
	context->ArrayPointer.colormode = MGLA_COLOR_FLOAT_RGBA;

	context->ArrayPointer.texcoords = (UBYTE *)&context->VertexBuffer->v.u0;
	context->ArrayPointer.texcoordstride = sizeof(MGLVertex);
	context->ArrayPointer.texcoordsize = 2;

	context->ArrayPointer.verts = (UBYTE *)&context->VertexBuffer->v.x;
	context->ArrayPointer.vertexstride = sizeof(MGLVertex);
	context->ArrayPointer.vertexsize = 3;

	context->ArrayPointer.lockfirst = 0;
	context->ArrayPointer.locksize = 0;
	context->ArrayPointer.transformed = 0;
	context->ArrayPointer.state = 0; /* pipeline state */

	context->VertexArrayPipeline  = GL_TRUE;

	/* Area: All triangles smaller than this will not be drawn */
	/* Surgeon: to prevent gaps, triangle-mesh areas are considered
	 * coherently. */
	context->MinTriArea         = 0.5f;

	context->CurrentPointSize     = 1.f;
	context->CurrentLineWidth     = 1.f;   /* GL's default width */
	/* GL 1.1 2.10.4's own default, and a deviation would protect nobody: every
	 * texgen caller in all six trees names its mode explicitly next to the
	 * enable (the model-draw sites and scenes in Heretic II and glxsglut, and
	 * the gears demos), so nothing observes this value. The default planes
	 * below are what makes it usable. */
	context->TexGenModeS = context->TexGenModeT = GL_EYE_LINEAR;

	/* GL's default current texture coordinate is (0,0,0,1), per unit. */
	context->CurTexU0 = context->CurTexV0 = 0.f;
	context->CurTexQ0 = 1.f;
	context->CurTexU1 = context->CurTexV1 = 0.f;

	/* GL's defaults for the state behind the index, edge-flag and read-buffer
	 * entry points. The read buffer starts at GL_FRONT, GL's default for a
	 * single-buffered context:
	 * GL_DOUBLEBUFFER answers FALSE (others.c), and the front is where
	 * GLReadPixels reads. */
	context->CurrentIndex         = 1.f;
	context->CurrentEdgeFlag      = GL_TRUE;
	context->ReadBufferMode       = GL_FRONT;
	context->DrawBufferMode       = GL_FRONT;
	context->IndexArrayPointer    = NULL;
	context->IndexArrayType       = GL_FLOAT;
	context->IndexArrayStride     = 0;
	context->EdgeFlagArrayPointer = NULL;
	context->EdgeFlagArrayStride  = 0;
	/* GL_NORMAL_ARRAY: disabled and unbound, GL's defaults. The gather tests
	 * the pointer as well as the enable bit, so NULL here is what keeps an
	 * enabled-but-unbound array from being read. */
	context->NormalArrayPointer   = NULL;
	context->NormalArrayType      = GL_FLOAT;
	context->NormalArrayStride    = 0;
	context->NormalArrayStep      = 3 * (GLint)sizeof(GLfloat);

	/* The three state-only capabilities (context.h), all disabled by GL
	 * default. */
	context->PolygonOffsetLine_State    = GL_FALSE;
	context->PolygonOffsetPoint_State   = GL_FALSE;
	context->SharedTexturePalette_State = GL_FALSE;

	/* GL's default texgen planes: S = (1,0,0,0), T = (0,1,0,0), object and
	 * eye alike. The eye pair needs no inverse-modelview transform here --
	 * at context creation the modelview is the identity. */
	context->ObjectPlaneS[0] = context->EyePlaneS[0] = 1.f;
	context->ObjectPlaneS[1] = context->EyePlaneS[1] = 0.f;
	context->ObjectPlaneS[2] = context->EyePlaneS[2] = 0.f;
	context->ObjectPlaneS[3] = context->EyePlaneS[3] = 0.f;
	context->ObjectPlaneT[0] = context->EyePlaneT[0] = 0.f;
	context->ObjectPlaneT[1] = context->EyePlaneT[1] = 1.f;
	context->ObjectPlaneT[2] = context->EyePlaneT[2] = 0.f;
	context->ObjectPlaneT[3] = context->EyePlaneT[3] = 0.f;

	/* We set all clipflags by default: */

	context->ClipFlags = (MGL_CLIP_NEGW | MGL_CLIP_FRONT | MGL_CLIP_BACK | MGL_CLIP_RIGHT | MGL_CLIP_LEFT | MGL_CLIP_BOTTOM | MGL_CLIP_TOP);

	context->GuardBand	    = g_req.guardBand;

	GLMatrixInit(context);

	D(("MGLInitContext: exit OK\n"));

	context->LiveCounted = GL_TRUE;
	s_live_contexts++;

	return GL_TRUE;
}

void *MGLCreateContext(int offx, int offy, int w, int h)
{
	GLcontext context;
	v3d_mem selfMem;
	V3DDevice tempDevice;

	/* v3d_mem_alloc/MEMF_CLEAR instead of malloc+memset, matching every
	 * other allocation in this driver -- no explicit memset needed after,
	 * AllocVec's own MEMF_CLEAR already zeroes it. v3d_mem_alloc only reads
	 * device->sysbase and read-modify-writes device->BytesAllocated, so a
	 * throwaway, zeroed local device works fine for this one early call --
	 * the real context->device isn't usable yet (this allocation IS what
	 * makes it exist). context->selfMem (below) remembers the full v3d_mem
	 * record so MGLDeleteContext's own cleanup can free it the normal way,
	 * via v3d_mem_free(device, &selfMem), same as every other allocation. */
	memset(&tempDevice, 0, sizeof(tempDevice));
	tempDevice.sysbase = *(struct ExecBase**)4L;

	if (v3d_mem_alloc(&tempDevice, &selfMem, sizeof(struct GLcontext_t)) < 0)
	{
		/* OF: this failure message (MiniGL source). */
		E(("Error: Can't get %lu bytes of memory for context\n", (unsigned long)sizeof(struct GLcontext_t)));
		return NULL;
	}
	context = (GLcontext)selfMem.hostptr;
	context->selfMem = selfMem;

	context->device.sysbase = tempDevice.sysbase;
	context->device.dosbase = (struct DOSBase*)DOSBase;

	D(("MGLCreateContext: enter, w=%ld h=%ld windowMode=%ld\n", (LONG)w, (LONG)h, (LONG)g_req.windowMode));

	if (v3d_init(&context->device) != 0)
	{
		E(("MGLCreateContext: v3d_init failed\n"));
		E(("Error: v3d_init failed\n"));
		v3d_mem_free(&context->device, &context->selfMem);
		return NULL;
	}
	D(("MGLCreateContext: v3d_init OK\n"));

	if (g_req.windowMode == GL_FALSE)
	{
		if (GL_FALSE == vid_OpenDisplay(context, w,h, GL_FALSE))
		{
			v3d_free(&context->device);
			v3d_mem_free(&context->device, &context->selfMem);
			E(("MGLCreateContext: vid_OpenDisplay failed\n"));
			E(("Error: opening of display failed\n"));
			return NULL;
		}
		D(("MGLCreateContext: vid_OpenDisplay OK\n"));
	}
	else
	{
		if (GL_FALSE == vid_OpenWindow(context, w,h))
		{
			v3d_free(&context->device);
			v3d_mem_free(&context->device, &context->selfMem);
			E(("MGLCreateContext: vid_OpenWindow failed\n"));
			E(("Error: opening of display failed\n"));
			return NULL;
		}
		D(("MGLCreateContext: vid_OpenWindow OK\n"));
	}

	if (GL_FALSE == MGLInitContext(context))
	{
		E(("MGLCreateContext: MGLInitContext failed\n"));
		E(("Error: initalisation of context failed\n"));
		MGLDeleteContext(context);
		return NULL;
	}
	D(("MGLCreateContext: MGLInitContext OK\n"));

	GLDepthRange(context, 0.0, 1.0);
	GLViewport(context, offx, offy, w, h);
	/* GL 1.1 table 6.5: the clear colour starts at (0,0,0,0). The original
	 * MiniGL set it to opaque white here, which every app that clears before
	 * calling glClearColor inherits. */
	GLClearColor(context, 0.0, 0.0, 0.0, 0.0);

	D(("MGLCreateContext: exit OK\n"));

	return context;
}

/*
 * Render into a window the application already opened. Deliberately
 * a near-copy of MGLCreateContext above rather than a shared helper: the two
 * differ only in which vid_* call they make, and keeping them side by side makes
 * that one difference obvious instead of hiding it behind a mode flag.
 *
 * mglChooseWindowMode is IGNORED here, and that is correct -- the caller has
 * settled the question by handing us a window. g_req.windowMode still governs
 * MGLCreateContext, which is the only place it ever meant anything.
 */
void *MGLCreateContextFromWindow(struct Window *window)
{
	GLcontext context;
	v3d_mem selfMem;
	V3DDevice tempDevice;
	int w, h;

	if (!window)
	{
		E(("MGLCreateContextFromWindow: NULL window\n"));
		return NULL;
	}

	/* INNER dimensions: the borders belong to Intuition, and rendering into
	 * them would put geometry under the title bar and the sizing gadget. */
	w = (int)window->Width  - (int)window->BorderLeft - (int)window->BorderRight;
	h = (int)window->Height - (int)window->BorderTop  - (int)window->BorderBottom;

	if (w <= 0 || h <= 0)
	{
		E(("MGLCreateContextFromWindow: window inner area is %ldx%ld\n", (LONG)w, (LONG)h));
		return NULL;
	}

	memset(&tempDevice, 0, sizeof(tempDevice));
	tempDevice.sysbase = *(struct ExecBase**)4L;

	if (v3d_mem_alloc(&tempDevice, &selfMem, sizeof(struct GLcontext_t)) < 0)
	{
		E(("Error: Can't get %lu bytes of memory for context\n", (unsigned long)sizeof(struct GLcontext_t)));
		return NULL;
	}
	context = (GLcontext)selfMem.hostptr;
	context->selfMem = selfMem;

	context->device.sysbase = tempDevice.sysbase;
	context->device.dosbase = (struct DOSBase*)DOSBase;

	D(("MGLCreateContextFromWindow: enter, inner %ldx%ld\n", (LONG)w, (LONG)h));

	if (v3d_init(&context->device) != 0)
	{
		E(("MGLCreateContextFromWindow: v3d_init failed\n"));
		E(("Error: v3d_init failed\n"));
		v3d_mem_free(&context->device, &context->selfMem);
		return NULL;
	}

	if (GL_FALSE == vid_AdoptWindow(context, window, w, h))
	{
		v3d_free(&context->device);
		v3d_mem_free(&context->device, &context->selfMem);
		E(("MGLCreateContextFromWindow: vid_AdoptWindow failed\n"));
		E(("Error: could not render into the supplied window\n"));
		return NULL;
	}

	if (GL_FALSE == MGLInitContext(context))
	{
		E(("MGLCreateContextFromWindow: MGLInitContext failed\n"));
		E(("Error: initalisation of context failed\n"));
		MGLDeleteContext(context);
		return NULL;
	}

	GLDepthRange(context, 0.0, 1.0);
	GLViewport(context, 0, 0, w, h);
	/* GL-conformant default, as in MGLCreateContext above. */
	GLClearColor(context, 0.0, 0.0, 0.0, 0.0);

	D(("MGLCreateContextFromWindow: exit OK\n"));

	return context;
}

/*
 * Render into a bitmap the application owns; it presents, we do not. See the
 * header comment on vid_AdoptBitMap and the prototype in gl.h for why this
 * exists separately from the window form.
 */
void *MGLCreateContextFromBitMap(struct BitMap *bitmap)
{
	GLcontext context;
	v3d_mem selfMem;
	V3DDevice tempDevice;
	int w, h;

	if (!bitmap)
	{
		E(("MGLCreateContextFromBitMap: NULL bitmap\n"));
		return NULL;
	}

	w = (int)GetBitMapAttr(bitmap, BMA_WIDTH);
	h = (int)GetBitMapAttr(bitmap, BMA_HEIGHT);

	if (w <= 0 || h <= 0)
	{
		E(("MGLCreateContextFromBitMap: bitmap is %ldx%ld\n", (LONG)w, (LONG)h));
		return NULL;
	}

	/* The 4-bytes-per-pixel requirement is enforced in vid_AdoptBitMap, off the
	 * bytes-per-row the probe lock returns -- NOT off BMA_DEPTH, which reports
	 * 24 for a truecolour bitmap because alpha is not depth. See that check. */

	memset(&tempDevice, 0, sizeof(tempDevice));
	tempDevice.sysbase = *(struct ExecBase**)4L;

	if (v3d_mem_alloc(&tempDevice, &selfMem, sizeof(struct GLcontext_t)) < 0)
	{
		E(("Error: Can't get %lu bytes of memory for context\n", (unsigned long)sizeof(struct GLcontext_t)));
		return NULL;
	}
	context = (GLcontext)selfMem.hostptr;
	context->selfMem = selfMem;

	context->device.sysbase = tempDevice.sysbase;
	context->device.dosbase = (struct DOSBase*)DOSBase;

	D(("MGLCreateContextFromBitMap: enter, %ldx%ld\n", (LONG)w, (LONG)h));

	if (v3d_init(&context->device) != 0)
	{
		E(("MGLCreateContextFromBitMap: v3d_init failed\n"));
		E(("Error: v3d_init failed\n"));
		v3d_mem_free(&context->device, &context->selfMem);
		return NULL;
	}

	if (GL_FALSE == vid_AdoptBitMap(context, bitmap, w, h))
	{
		v3d_free(&context->device);
		v3d_mem_free(&context->device, &context->selfMem);
		E(("MGLCreateContextFromBitMap: vid_AdoptBitMap failed\n"));
		E(("Error: could not render into the supplied bitmap\n"));
		return NULL;
	}

	if (GL_FALSE == MGLInitContext(context))
	{
		E(("MGLCreateContextFromBitMap: MGLInitContext failed\n"));
		E(("Error: initalisation of context failed\n"));
		MGLDeleteContext(context);
		return NULL;
	}

	GLDepthRange(context, 0.0, 1.0);
	GLViewport(context, 0, 0, w, h);
	/* GL-conformant default, as in MGLCreateContext above. */
	GLClearColor(context, 0.0, 0.0, 0.0, 0.0);

	D(("MGLCreateContextFromBitMap: exit OK\n"));

	return context;
}


void MGLDeleteContext(GLcontext context)
{
	GLint current,peak;

	/* Olivier Fabre: the NULL-context guard (MiniGL source). */
	if( !context ) return;

	if (context->v3dBitMap) vid_CloseWindow(context);
	else                    vid_CloseDisplay(context, GL_FALSE);

	/* Back to the documented defaults for whoever creates the next context.
	 * In the resident minigl.library these statics outlive the program that
	 * set them: without this a later program that never calls the setter
	 * inherits the previous one's choice -- most visibly g_req.windowMode, which
	 * would open a game WINDOWED because the program before it asked for that.
	 * MGLResizeContext keeps the context and its settings, so it is unaffected;
	 * none of these is read after context creation. */
	vid_ResetRequests();

	v3d_free(&context->device);

	FreeMtex();

	if (context->NormalBuffer) free(context->NormalBuffer);

	if (context->WBuffer) free(context->WBuffer);

	if (context->ElementIndex) free(context->ElementIndex);

	if (context->ElementTexS) free(context->ElementTexS);

	if (context->ElementTexT) free(context->ElementTexT);

	if (context->VertexBuffer) free(context->VertexBuffer);

	{
		extern void d_FreeSeq(void);
		extern void d_FreeWire(void);
		extern void dl_FreeAll(void);

		if (context->LiveCounted)
		{
			context->LiveCounted = GL_FALSE;
			if (s_live_contexts > 0)
				s_live_contexts--;
		}
		/* The display lists are this context's (it is the running one here:
		 * dlist.c's state travels with the context, draw.c
		 * mglv3d_ContextSwitch). The vertex-number table and the wireframe
		 * buffer are shared by every context: only the last one takes them
		 * along. */
		dl_FreeAll();
		if (s_live_contexts == 0)
		{
			d_FreeSeq();
			d_FreeWire();
		}
	}

	/* Zeroed with the free: mglTexMemStat below walks the table. */
	if (context->textureObjects) free(context->textureObjects);
	context->textureObjects = NULL;

	if (context->GeneratedTextures) free (context->GeneratedTextures);

	/* Allocated unconditionally at context creation whether a paletted texture
	 * is ever uploaded or not, so every context leaked 1 KB. In the resident
	 * minigl.library that accumulates across every program that runs. */
	if (context->PaletteData) free(context->PaletteData);

	{
		extern void tex_ResetStats(void);

		/* A non-zero current here is texture memory not given back -- this
		 * context's or, with several contexts alive, the others' too (the
		 * counters are the library's). The counters are file statics, so they are reset too: in the
		 * resident library the next program would inherit this one's peak --
		 * but only with the last context, since they count every context's
		 * textures. */
		MGLTexMemStat(context, &current, &peak);
		if (current != 0)
			D(("Warning: %ld bytes of texture memory still charged at context delete\n",
			       (long)current));
		if (s_live_contexts == 0)
			tex_ResetStats();
	}

	/*
	 * THE CURRENT-CONTEXT POINTER DIES WITH THE CONTEXT. Everything above has
	 * been freed, including the struct itself in the line below, so leaving
	 * mini_CurrentContext pointing at it makes the next gl* call -- they all
	 * dereference it through gl.h's macros -- read freed memory.
	 *
	 * In the resident minigl.library this matters beyond one program: the
	 * pointer is a library-side global, so it OUTLIVES the process that set it
	 * and the next program to run would start with it aimed at the dead one's
	 * memory. glut.c already cleared it by hand for exactly this reason.
	 *
	 * Only when it is this context: deleting some other context must not
	 * disturb a current one.
	 */
	if (mini_CurrentContext == context)
		mini_CurrentContext = NULL;

	v3d_mem_free(&context->device, &context->selfMem);
}

#define ED (flag == GL_TRUE?GL_TRUE:GL_FALSE)

extern void tex_SetEnv(GLcontext context, GLenum env);

/* Surgeon: the const parameters (MiniGL source). */
void MGLSetState(GLcontext context, const GLenum cap, const GLboolean flag)
{
	int active = context->ActiveTexture;

	switch(cap)
	{
		case GL_ALPHA_TEST:
			context->AlphaTest_State = flag;
			context->backend.alpha_test_enable = flag;
		break;
		case GL_BLEND:
			context->Blend_State = flag;
		break;
		case GL_TEXTURE_2D:
			context->Texture2D_State[active] = flag;
		break;
		case GL_TEXTURE_GEN_S:
			context->TextureGenS_State = flag;
			break;
		case GL_TEXTURE_GEN_T:
			context->TextureGenT_State = flag;
			break;
		case GL_FOG:
			/* backend.fog_enable is fog_Set's job (fog.c), not mirrored
			 * here -- see this file's header comment. */
			context->FogDirty = GL_TRUE;
			context->Fog_State = flag;
			break;
		case GL_SCISSOR_TEST:
			context->Scissor_State = flag;
			context->backend.scissor_enable = flag;
			break;
		case GL_CULL_FACE:
			context->CullFace_State = flag;
			break;
		case GL_DEPTH_WRITEMASK:
			/*
			 * DepthMask is the field that MATTERS: draw.c derives
			 * z_updates_enable from DepthTest_State && DepthMask, and
			 * mgl_QueryState answers GL_DEPTH_WRITEMASK from it.
			 */
			context->DepthMask = flag ;
		break ;
		case GL_DEPTH_TEST:
			context->DepthTest_State = flag;
			v3d_update_depth_ez_dir(context);
			break;
		case GL_DITHER:
			context->Dither_State = flag;
			break;
		case GL_POINT_SMOOTH:
			context->PointSmooth_State = flag;
			break;
		case MGL_PERSPECTIVE_MAPPING:
			/* Stored only so glIsEnabled can answer it. No hardware toggle
			 * exists: the non-perspective CL packet is never emitted, so
			 * nothing reads this to render -- see the header comment. */
			context->PerspectiveMapping_State = flag;
			break;
		case MGL_Z_OFFSET:
			/* A flag of its own, separate from GL_POLYGON_OFFSET_FILL
			 * below: either one enables the hardware depth offset, but the
			 * two entry points carry different quantities -- see draw.c's
			 * `edo` block, which converts this one's mglSetZOffset delta and
			 * passes glPolygonOffset's units straight through. */
			context->ZOffset_State = flag;
			break;
		case GL_POLYGON_OFFSET_FILL:
			context->PolygonOffsetFill_State = flag;
			break;
		case MGL_ARRAY_TRANSFORMATIONS:
			context->VertexArrayPipeline = flag;
			break;
		/* State only -- see the comment on these fields in context.h for why
		 * each has nothing to drive. Named here so enabling them is not an
		 * error: applications enable the palette as a matter of course, and
		 * a pending error can end the run (see the default arm below). */
		case GL_POLYGON_OFFSET_LINE:
			context->PolygonOffsetLine_State = flag;
			break;
		case GL_POLYGON_OFFSET_POINT:
			context->PolygonOffsetPoint_State = flag;
			break;
		case GL_SHARED_TEXTURE_PALETTE_EXT:
			context->SharedTexturePalette_State = flag;
			break;
		/* Accepted and stored; nothing to drive (see context.h). Games enable
		 * GL_NORMALIZE for scaled models and GL_LINE_SMOOTH for nicer lines
		 * as a matter of course; refusing them set GL_INVALID_ENUM, which a
		 * client that checks glGetError takes as fatal. */
		case GL_NORMALIZE:
			context->Normalize_State = flag;
			break;
		case GL_LINE_SMOOTH:
			context->LineSmooth_State = flag;
			break;

		/* Lighting. The fold has to be redone on BOTH of these, not just on the
		 * glLight/glMaterial setters, because LitBase sums the ambient of every
		 * ENABLED light: switching a light on or off changes that sum without any
		 * setter being called. The serial bump goes with it, or the uniform memo
		 * in draw.c hands a second draw in the same frame the first draw's block.
		 *
		 * GL_LIGHTING and GL_LIGHTi are separate state and both are needed: GL
		 * lights nothing with GL_LIGHTING off however many lights are on, and
		 * lights only emission and the light-model ambient with GL_LIGHTING on
		 * and every light off. */
		case GL_LIGHTING:
			/* No-change guard, and it is not micro-optimisation: gl_ClearViaQuad
			 * forces this off and restores it around every quad-path clear, so a
			 * game that never touches lighting would otherwise pay two folds per
			 * clear forever. With the guard those two calls are both
			 * GL_FALSE -> GL_FALSE and cost one comparison each. */
			if (context->Lighting_State == flag)
				break;

			context->Lighting_State = flag;
			context->LightSerial++;
			light_Fold(context);
			break;

		case GL_COLOR_MATERIAL:
			/* Same no-change guard as GL_LIGHTING: an application that toggles
			 * this per object would otherwise pay a fold per toggle. */
			if (context->ColorMaterial_State == flag)
				break;

			context->ColorMaterial_State = flag;
			context->LightSerial++;
			light_Fold(context);
			break;

		case GL_LIGHT0: case GL_LIGHT1: case GL_LIGHT2: case GL_LIGHT3:
		case GL_LIGHT4: case GL_LIGHT5: case GL_LIGHT6: case GL_LIGHT7:
		{
			GLuint bit  = 1U << (cap - GL_LIGHT0);
			GLuint want = flag ? bit : 0u;

			if ((context->LightMask & bit) == want)
				break;                  /* same guard as GL_LIGHTING above */

			context->LightMask = flag ? (context->LightMask | bit)
			                          : (context->LightMask & ~bit);

			context->LightSerial++;
			light_Fold(context);
			break;
		}

		default:
			/* A capability this driver does not implement. glGetError reports it
			 * as GL_INVALID_ENUM; GLFlagError (gl.h) keeps an earlier error the
			 * application has not read yet, as GL specifies.
			 *
			 * No state changes and nothing is logged -- a game could make
			 * this call every frame.
			 *
			 * The switch above is meant to be exhaustive for the capabilities
			 * real applications enable: an application that checks glGetError
			 * may treat a pending error as fatal, so a capability falling
			 * through to here is not merely ignored, it can end the run. */
			GLFlagError(context, 1, GL_INVALID_ENUM);
			break;
	}
}
#undef ED

GLint mglGetSupportedScreenModes(MGLScreenModeCallback CallbackFn)
{
	/* No V3D equivalent of Warp3D's screen-mode enumeration -- see this
	 * file's header comment. */
	return MGL_SM_BESTMODE;
}

void *MGLCreateContextFromID(GLint id, GLint *width, GLint *height)
{
	/* No V3D equivalent of Warp3D's ID-based context creation -- see this
	 * file's header comment. MGLCreateContext (explicit w/h) is the real,
	 * ported path.
	 *
	 * REFUSE HONESTLY. Returning NULL alone is not enough: a caller that
	 * ignores the return value and uses the two outputs would read
	 * uninitialised stack. Both are always written, so failure is
	 * 0 x 0 -- a size that cannot be mistaken for a mode and fails visibly at
	 * glViewport. The current-context global is deliberately NOT touched:
	 * there is no context to make current, and clearing an existing one would
	 * turn a failed call into a broken program. */
	(void)id;
	if (width)  *width  = 0;
	if (height) *height = 0;
	return NULL;
}

void MGLMinTriArea(GLcontext context, GLfloat area)
{
	context->MinTriArea = area;
}

/* The flip that writes the HVS plane pointer itself, out of line and
 * explicitly noinline: MGLSwitchDisplay runs every frame and only a
 * multi-buffered unsynced context comes here, so none of this belongs in that
 * function's instruction stream. Clears ImmediateFlip if the plane turns out
 * not to be ours, which is what sends the caller to ChangeScreenBuffer. */
static __attribute__((noinline)) void mgl_ImmediateFlip(GLcontext context, int show, int next)
{
				/* OUR OWN FLIP: the plane's address word in every list copy,
				 * and nothing else. The HVS picks it up as it scans, so the
				 * change lands wherever the beam happens to be -- one tear
				 * line, with a complete frame either side of it. No OS call,
				 * no message, no blank to wait for.
				 *
				 * READ BEFORE WRITING, EVERY FRAME. The display-list memory is
				 * one pool shared by every screen, and the card reallocates a
				 * plane on any real panning -- a mode change, a screen opening
				 * or closing -- so these offsets can come to belong to someone
				 * else's plane. The word still holding the buffer this flip
				 * displaced is the proof that it is still ours. When it does
				 * not, nothing is written and the flip falls back to
				 * ChangeScreenBuffer for the rest of the context's life. */
				ULONG expect = 0xc0000000UL | context->BufVmembase[context->ShownNr];
				ULONG v = 0xc0000000UL | context->BufVmembase[show];
				int   i, ours = 1;

				for (i = 0; i < context->hvsLists; i++)
					if (mgl_hvs_rd(MGL_HVS_DISPLIST
					               + (context->hvsList[i] + context->hvsAddrWord) * 4)
					    != expect)
						ours = 0;

				/* Not the buffer we displaced -- but is it still OUR plane? Any
				 * of our buffers in every copy says yes, and that only our idea
				 * of what is displayed went stale, which is what the card writing
				 * its own address back looks like. Adopt it and carry on. */
				if (!ours)
				{
					int b;

					for (b = 0; b < context->NumBuffers; b++)
					{
						ULONG want = 0xc0000000UL | context->BufVmembase[b];
						int   all = 1;

						for (i = 0; i < context->hvsLists; i++)
							if (mgl_hvs_rd(MGL_HVS_DISPLIST
							               + (context->hvsList[i] + context->hvsAddrWord) * 4)
							    != want)
								all = 0;
						if (all)
						{
							context->ShownNr = b;
							show = (b + 1 < context->NumBuffers) ? b + 1 : 0;
							next = (show + 1 < context->NumBuffers) ? show + 1 : 0;
							v = 0xc0000000UL | context->BufVmembase[show];
							/* Our idea of the rotation went stale with it. */
							context->PendingShow = -1;
							ours = 1;
							context->hvsResyncs++;
							break;
						}
					}
				}

				if (!ours)
				{
					/* The layout stays: another screen owns the plane for now, and
					 * mgl_HvsRegained watches for it coming back. */
					context->hvsLost = GL_TRUE;
					context->PendingShow = -1;
					mgl_ResolveSyncWait(context);
					D(("MGLSwitchDisplay: the HVS plane is not ours (%ld resync(s) before this) -- ChangeScreenBuffer until it is again\n",
					   (LONG)context->hvsResyncs));
				}
				else
				{
					for (i = 0; i < context->hvsLists; i++)
						mgl_hvs_wr(MGL_HVS_DISPLIST
						           + (context->hvsList[i] + context->hvsAddrWord) * 4,
						           v);

					context->ShownNr = show;
					context->BufNr   = next;

					context->vmembase = context->BufVmembase[context->BufNr];
					context->bprow    = context->BufBprow[context->BufNr];
				}
}

/* One on display, one held back, one free -- and the three indices sum to 3,
 * so naming two names the third. gl_FrameBegin already waited for the held-back
 * buffer at the top of this frame, which is why nothing waits here: the render
 * just submitted runs on into the free buffer while the display changes. */
/* Is the plane ours again? The word index is remembered from the discovery at
 * open, so this is one read of the live list offset and one per buffer -- cheap
 * enough for every frame on the slow path, where mgl_FindPlaneWord's WaitTOF
 * sampling would cost a field each time. A second list copy coming back later
 * trips the flip's own read-before-write, which lands here again. */
static void mgl_HvsRegained(GLcontext context)
{
	ULONG off = mgl_hvs_rd(MGL_HVS_DISPLIST1);
	int   w, b;

	/* The WORD is searched for, not remembered: a resolution change moves it,
	 * because the card names the plane with its scaled address word when the
	 * screen is smaller than the display and the native one when it is not. */
	for (w = 0; w < MGL_HVS_WORDS; w++)
	{
		ULONG v = mgl_hvs_rd(MGL_HVS_DISPLIST + (off + w) * 4);

		for (b = 0; b < context->NumBuffers; b++)
		{
			if (v != (0xc0000000UL | context->BufVmembase[b]))
				continue;

			context->hvsList[0]  = off;
			context->hvsLists    = 1;
			context->hvsAddrWord = w;
			context->ShownNr     = b;
			context->hvsLost     = GL_FALSE;
			mgl_ResolveSyncWait(context);
			E(("MGLSwitchDisplay: the HVS plane is ours again (list +%ld, word +%ld, buffer %ld) -- own plane write resumes\n",
			   (LONG)off, (LONG)w, (LONG)b));
			return;
		}
	}
}

/* The buffer that is neither on display nor held back. A search rather than
 * 3 - shown - held: an inconsistent pair can then only name a wrong buffer,
 * never an index off the end -- where Buffers[] would yield a garbage pointer
 * to LockBitMapTags and BufVmembase[] a garbage render target. */
static int mgl_FreeBuffer(GLcontext context, int shown, int held)
{
	int b;

	for (b = 0; b < context->NumBuffers; b++)
		if (b != shown && b != held)
			return b;
	return 0;
}

static __attribute__((noinline)) void mgl_FlipBehind(GLcontext context,
                                                     GLboolean submitted)
{
	int show = context->PendingShow;

	context->PendingShow = submitted ? context->BufNr : -1;

	if (show < 0)
	{
		/* Nothing held back yet, but still move off the buffer just rendered
		 * into, or the next frame overwrites a frame that was never shown. */
		context->BufNr = mgl_FreeBuffer(context, context->ShownNr,
		                                context->PendingShow);

		context->vmembase = context->BufVmembase[context->BufNr];
		context->bprow    = context->BufBprow[context->BufNr];
		return;
	}

	/* Clear in every normal frame. A caller that reached here without a
	 * gl_FrameBegin has not waited, and showing a buffer mid-render is the one
	 * thing this must never do -- so wait, and lose the overlap for that frame. */
	if (context->BufRenderPending[show])
		MGLFlushPendingRender(context);

	mgl_ImmediateFlip(context, show,
	                  mgl_FreeBuffer(context, show, context->PendingShow));
}
