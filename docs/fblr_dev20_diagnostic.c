/*
 * REFERENCE ONLY - last diagnostic build (dev build 20, before the public 0.1.0), kept for future investigations.
 * Not maintained; uses fixed addresses of the 2020-08 Steam build. Needs
 * stb_image_write.h (https://github.com/nothings/stb) at ../ext/ to compile.
 * Diagnostics: F5 period-2 state tracer + hardware watchpoints, F6 frame capture
 * (PNG) + call probes, F7 one render per tick, F8 RenderDelta toggle.
 *
 * FAST BEAT LOOP RACER GT - High Refresh Rate Mod (dinput8.dll proxy)
 *
 *  - Game logic is executed at a fixed 60 Hz (accumulator), independent of the
 *    display refresh rate, so the game no longer runs 2x/4x faster on 120/240 Hz.
 *  - Rendering runs every display frame. The state drawn is interpolated between
 *    the previous and the current logic tick:
 *      * Camera: eye / at / up / projection params are interpolated before the
 *        game's render callback (the game rebuilds its view/proj matrices from
 *        these inside the render callback) and restored afterwards.
 *      * Objects: the engine's matrix helpers (copy 0x42FD50, multiply 0x463370)
 *        are hooked during rendering only. Input matrices are tracked by address;
 *        when a matrix changed between ticks, an interpolated copy is fed to the
 *        helper instead. Game memory itself is never modified by this.
 *
 * Target: Main.exe (Steam build, 2020-08-09, 6,688,768 bytes). Addresses are
 * verified at startup; on mismatch the mod disables itself and only forwards
 * DirectInput8Create.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdint.h>
#include <d3d10.h>
#include <d3d10effect.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO_FREE_WARN
#include "../ext/stb_image_write.h"

#define THISCALL __attribute__((thiscall))

/* ---------------------------------------------------------------- addresses */
#define VA_PUSH_FRAMEMOVE   0x0041F76A  /* push 0x41ECB0 (DXUTSetCallbackFrameMove) */
#define VA_PUSH_FRAMERENDER 0x0041F7CE  /* push 0x41E320 (DXUTSetCallbackD3D10FrameRender) */
#define VA_FRAMEMOVE        0x0041ECB0
#define VA_FRAMERENDER      0x0041E320
#define VA_MTX_COPY         0x0042FD50  /* thiscall Matrix::operator=(ret*, const Matrix* src) */
#define VA_MTX_MUL          0x00463370  /* cdecl Mul(out, a, b) */
#define VA_CAM_UPDATE       0x00430260  /* thiscall Camera::Update() */
#define VA_FS_REFRESH_IMM   0x0041D319  /* imm32 of "mov dword [ecx+0x18], 60" (D3D10 fullscreen refresh) */
#define VA_FPSMGR_MINCOUNT  0x00466950  /* "jg +3" choosing max(frames,1) -> nop nop => always 1 frame per logic tick */
#define VA_G_FPSMGR         0x00A41598  /* FPS manager*, [mgr+0] = frame delta (in 1/60 s units) */
#define VA_G_DRAWMGR        0x00A44724  /* DrawManager*, +0x3A0 = render frame counter (0..15) */
#define VA_G_CAMERA         0x00A44738  /* current camera* */
#define CAMERA_SIZE         0x1E8
#define CAMERA_HDR_FLOATS   13          /* eye(3) at(3) up(3) params(4) = 0x00..0x33 */

typedef void  (__stdcall *FrameMoveFn)(double, float, void*);
typedef void  (__stdcall *FrameRenderFn)(void*, double, float, void*);
typedef void* (__cdecl   *MulFn)(float*, const float*, const float*);
typedef void* (THISCALL  *CopyFn)(float*, void*, const float*);
typedef void  (THISCALL  *CamUpdateFn)(void*);

static FrameMoveFn   oFrameMove   = (FrameMoveFn)VA_FRAMEMOVE;
static FrameRenderFn oFrameRender = (FrameRenderFn)VA_FRAMERENDER;
static CamUpdateFn   oCamUpdate   = (CamUpdateFn)VA_CAM_UPDATE;
static MulFn  oMul;   /* trampolines */
static CopyFn oCopy;

/* ---------------------------------------------------------------- config */
static struct {
    int    enable, interp, interpCamera, interpObjects, renderDelta, fpsMgrFix, diagKey, schedFix, drawKey, fxReplay, capFrames;
    int    logicHz, maxCatchUp, maxFps, fsRefresh, toggleKey, statsKey, log, deltaKey, syncKey;
    double minJump, jumpFactor, maxRotDeg, camMaxAngleDeg;
} cfg;

static char  g_dir[MAX_PATH];
static FILE* g_log;
static int   g_active;          /* patches installed */

static void logf_(const char* fmt, ...)
{
    if (!g_log) return;
    va_list ap; va_start(ap, fmt);
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    vfprintf(g_log, fmt, ap); fputc('\n', g_log); fflush(g_log);
    va_end(ap);
}

static double ini_f(const char* sec, const char* key, double def, const char* path)
{
    char buf[64], d[64]; snprintf(d, sizeof d, "%g", def);
    GetPrivateProfileStringA(sec, key, d, buf, sizeof buf, path);
    return atof(buf);
}

static const char* DEFAULT_INI =
"; FAST BEAT LOOP RACER GT - High Refresh Rate Mod\r\n"
"[General]\r\n"
"; 0 = mod off (game behaves like vanilla)\r\n"
"Enable=1\r\n"
"; Logic rate. Keep 60.\r\n"
"LogicHz=60\r\n"
"; Max logic ticks executed per rendered frame when catching up\r\n"
"MaxCatchUp=4\r\n"
"; Optional frame limiter (0 = off, rely on V-Sync)\r\n"
"MaxFPS=0\r\n"
"; Exclusive fullscreen refresh rate. The game forces 60 Hz there.\r\n"
";  0 = use the desktop's current refresh rate, -1 = leave the game's 60 Hz, N = N Hz\r\n"
"FullscreenRefreshRate=0\r\n"
"; Pass per-render-frame delta to the engine's frame-delta value while drawing\r\n"
"RenderDelta=1\r\n"
"; Replay render-side engine state for extra renders within a logic tick (fixes flickering)\r\n"
"RenderScheduleFix=1\r\n"
"\r\n"
"[Interpolation]\r\n"
"Enable=1\r\n"
"Camera=1\r\n"
"Objects=1\r\n"
"; Teleport / camera-cut detection: a move larger than\r\n"
";   max(MinJump, JumpFactor * recent camera speed per tick) is not interpolated\r\n"
"MinJump=5.0\r\n"
"JumpFactor=6.0\r\n"
"; Rotations larger than this per tick are not interpolated (e.g. spinning wheels)\r\n"
"MaxRotationDeg=60\r\n"
"; Camera view-direction change larger than this per tick = camera cut\r\n"
"CameraCutAngleDeg=45\r\n"
"\r\n"
"[Keys]\r\n"
"; Virtual-key codes. F10 = 0x79 (121) toggles interpolation, F9 = 0x78 (120) writes stats\r\n"
"ToggleInterpolation=121\r\n"
"DumpStats=120\r\n"
"; Diagnostics: F8 (119) toggles RenderDelta, F7 (118) toggles one-render-per-logic-tick\r\n"
"ToggleRenderDelta=119\r\n"
"ToggleOneRenderPerTick=118\r\n"
"; F6 (117): trace which game memory is modified by rendering (diagnostic)\r\n"
"RenderStateTrace=116\r\n"
"; F6 (117): compare draw calls of 1st/2nd render within a logic tick\r\n"
"DrawCallDiff=117\r\n"
"\r\n"
"[Debug]\r\n"
"Log=1\r\n";

static void load_config(void)
{
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%sFBLR_HighFPS.ini", g_dir);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) {
        FILE* f = fopen(path, "wb");
        if (f) { fputs(DEFAULT_INI, f); fclose(f); }
    }
    cfg.enable        = GetPrivateProfileIntA("General", "Enable", 1, path);
    cfg.logicHz       = GetPrivateProfileIntA("General", "LogicHz", 60, path);
    cfg.maxCatchUp    = GetPrivateProfileIntA("General", "MaxCatchUp", 4, path);
    cfg.maxFps        = GetPrivateProfileIntA("General", "MaxFPS", 0, path);
    cfg.fsRefresh     = GetPrivateProfileIntA("General", "FullscreenRefreshRate", 0, path);
    cfg.renderDelta   = GetPrivateProfileIntA("General", "RenderDelta", 1, path);
    cfg.fpsMgrFix     = GetPrivateProfileIntA("General", "FpsManagerFix", 0, path);
    cfg.schedFix      = GetPrivateProfileIntA("General", "RenderScheduleFix", 1, path);
    cfg.fxReplay      = GetPrivateProfileIntA("General", "EffectStateReplay", 0, path);
    cfg.capFrames     = GetPrivateProfileIntA("Debug", "CaptureFrames", 30, path);
    cfg.diagKey       = GetPrivateProfileIntA("Keys", "RenderStateTrace", VK_F5, path);
    cfg.drawKey       = GetPrivateProfileIntA("Keys", "DrawCallDiff", VK_F6, path);
    cfg.interp        = GetPrivateProfileIntA("Interpolation", "Enable", 1, path);
    cfg.interpCamera  = GetPrivateProfileIntA("Interpolation", "Camera", 1, path);
    cfg.interpObjects = GetPrivateProfileIntA("Interpolation", "Objects", 1, path);
    cfg.minJump       = ini_f("Interpolation", "MinJump", 5.0, path);
    cfg.jumpFactor    = ini_f("Interpolation", "JumpFactor", 6.0, path);
    cfg.maxRotDeg     = ini_f("Interpolation", "MaxRotationDeg", 60.0, path);
    cfg.camMaxAngleDeg= ini_f("Interpolation", "CameraCutAngleDeg", 45.0, path);
    cfg.toggleKey     = GetPrivateProfileIntA("Keys", "ToggleInterpolation", VK_F10, path);
    cfg.statsKey      = GetPrivateProfileIntA("Keys", "DumpStats", VK_F9, path);
    cfg.log           = GetPrivateProfileIntA("Debug", "Log", 1, path);
    cfg.deltaKey      = GetPrivateProfileIntA("Keys", "ToggleRenderDelta", VK_F8, path);
    cfg.syncKey       = GetPrivateProfileIntA("Keys", "ToggleOneRenderPerTick", VK_F7, path);
    if (cfg.logicHz < 10 || cfg.logicHz > 1000) cfg.logicHz = 60;
    if (cfg.maxCatchUp < 1) cfg.maxCatchUp = 1;
}

/* ---------------------------------------------------------------- patching */
static int bytes_eq(uintptr_t va, const char* hex)
{
    const uint8_t* p = (const uint8_t*)va;
    for (int i = 0; hex[0] && hex[1]; ) {
        unsigned v; sscanf(hex, "%2x", &v);
        if (p[i++] != (uint8_t)v) return 0;
        hex += 2; while (*hex == ' ') hex++;
    }
    return 1;
}

static void write_mem(uintptr_t va, const void* src, size_t n)
{
    DWORD old; VirtualProtect((void*)va, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)va, src, n);
    VirtualProtect((void*)va, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)va, n);
}

static void* make_detour(uintptr_t target, void* hook, int stolen)
{
    uint8_t* tr = (uint8_t*)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tr) return NULL;
    memcpy(tr, (void*)target, stolen);
    tr[stolen] = 0xE9;
    *(int32_t*)(tr + stolen + 1) = (int32_t)(target + stolen - ((uintptr_t)tr + stolen + 5));
    uint8_t jmp[16]; memset(jmp, 0x90, sizeof jmp); jmp[0] = 0xE9;
    *(int32_t*)(jmp + 1) = (int32_t)((uintptr_t)hook - (target + 5));
    write_mem(target, jmp, stolen);
    return tr;
}

/* ---------------------------------------------------------------- math */
typedef struct { float m[16]; } Mtx;

static int is_affine(const float* m)
{
    return fabsf(m[3]) < 1e-5f && fabsf(m[7]) < 1e-5f && fabsf(m[11]) < 1e-5f && fabsf(m[15] - 1.f) < 1e-5f;
}

static void mat3_to_quat(const float r[9], float q[4]) /* r row-major, orthonormal */
{
    float t = r[0] + r[4] + r[8];
    if (t > 0.f) {
        float s = sqrtf(t + 1.f) * 2.f;
        q[3] = 0.25f * s; q[0] = (r[5] - r[7]) / s; q[1] = (r[6] - r[2]) / s; q[2] = (r[1] - r[3]) / s;
    } else if (r[0] > r[4] && r[0] > r[8]) {
        float s = sqrtf(1.f + r[0] - r[4] - r[8]) * 2.f;
        q[3] = (r[5] - r[7]) / s; q[0] = 0.25f * s; q[1] = (r[3] + r[1]) / s; q[2] = (r[6] + r[2]) / s;
    } else if (r[4] > r[8]) {
        float s = sqrtf(1.f + r[4] - r[0] - r[8]) * 2.f;
        q[3] = (r[6] - r[2]) / s; q[0] = (r[3] + r[1]) / s; q[1] = 0.25f * s; q[2] = (r[7] + r[5]) / s;
    } else {
        float s = sqrtf(1.f + r[8] - r[0] - r[4]) * 2.f;
        q[3] = (r[1] - r[3]) / s; q[0] = (r[6] + r[2]) / s; q[1] = (r[7] + r[5]) / s; q[2] = 0.25f * s;
    }
}

static void quat_to_mat3(const float q[4], float r[9])
{
    float x = q[0], y = q[1], z = q[2], w = q[3];
    r[0] = 1 - 2*(y*y + z*z); r[1] = 2*(x*y + z*w);     r[2] = 2*(x*z - y*w);
    r[3] = 2*(x*y - z*w);     r[4] = 1 - 2*(x*x + z*z); r[5] = 2*(y*z + x*w);
    r[6] = 2*(x*z + y*w);     r[7] = 2*(y*z - x*w);     r[8] = 1 - 2*(x*x + y*y);
}

static float det3(const float r[9])
{
    return r[0]*(r[4]*r[8]-r[5]*r[7]) - r[1]*(r[3]*r[8]-r[5]*r[6]) + r[2]*(r[3]*r[7]-r[4]*r[6]);
}

/* ---------------------------------------------------------------- state */
static double g_freq, g_step, g_acc, g_logicTime, g_alpha = 1.0, g_renderDeltaFrames = 1.0;
static LONGLONG g_lastQpc, g_lastRenderQpc;
static uint32_t g_tick = 1, g_lastRenderTick;
static DWORD    g_mainThread;
static int      g_inRender, g_interpOn = 1, g_renderDeltaOn = 1, g_oneRenderPerTick = 0;
static uintptr_t g_stackLo, g_stackHi;
static double   g_camSpeed;          /* decaying max of camera movement per tick */
static double   g_jumpLimit = 1e30;

/* camera snapshots */
static struct { void* cam; float hdr[CAMERA_HDR_FLOATS]; uint32_t tick; int valid; } g_camPrev, g_camCur;

/* stats */
static struct { uint32_t hkMainRender, hkOtherThread, hkOutside, rejStack, rejCam, renders, ticks, interpObj, passObj, volObj, rejectJump, rejectRot, camInterp, camCut, entries, clears; double maxCamStep; } st;

/* ----------------------------------------------- tracked-matrix table */
#define TBL_BITS 16
#define TBL_SIZE (1u << TBL_BITS)
typedef struct {
    uintptr_t key;
    uint32_t  curTick, prevTick, lastSeen;
    uint8_t   isVolatile, written;
    float     cur[16], prev[16];
} Entry;
static Entry*   g_tbl;
static uint32_t g_tblCount;

static Entry* tbl_get(uintptr_t key, int create)
{
    uint32_t h = (uint32_t)((key >> 4) * 2654435761u) >> (32 - TBL_BITS);
    for (uint32_t i = 0; i < TBL_SIZE; i++) {
        Entry* e = &g_tbl[(h + i) & (TBL_SIZE - 1)];
        if (e->key == key) return e;
        if (e->key == 0) {
            if (!create) return NULL;
            if (g_tblCount > TBL_SIZE * 7 / 10) {           /* full: start over */
                memset(g_tbl, 0, sizeof(Entry) * TBL_SIZE); g_tblCount = 0; st.clears++;
                return tbl_get(key, create);
            }
            memset(e, 0, sizeof *e); e->key = key; g_tblCount++;
            return e;
        }
    }
    return NULL;
}

static int on_stack(uintptr_t p) { return p >= g_stackLo && p < g_stackHi; }
static int in_camera(uintptr_t p)
{
    uintptr_t c = *(uintptr_t*)VA_G_CAMERA;
    return c && p >= c && p < c + CAMERA_SIZE;
}

#define RING 256
static Mtx      g_ring[RING];
static uint32_t g_ringPos;

static const float* interp_matrix(Entry* e, const float* fallback)
{
    const float *a = e->prev, *b = e->cur;
    float t = (float)g_alpha;
    if (!is_affine(a) || !is_affine(b)) return fallback;

    float dx = b[12]-a[12], dy = b[13]-a[13], dz = b[14]-a[14];
    if (dx*dx + dy*dy + dz*dz > g_jumpLimit * g_jumpLimit) { st.rejectJump++; return fallback; }

    Mtx* o = &g_ring[g_ringPos++ & (RING - 1)];
    float sa[3], sb[3], ra[9], rb[9];
    for (int i = 0; i < 3; i++) {
        sa[i] = sqrtf(a[i*4]*a[i*4] + a[i*4+1]*a[i*4+1] + a[i*4+2]*a[i*4+2]);
        sb[i] = sqrtf(b[i*4]*b[i*4] + b[i*4+1]*b[i*4+1] + b[i*4+2]*b[i*4+2]);
        if (sa[i] < 1e-8f || sb[i] < 1e-8f) goto elementwise;
        for (int j = 0; j < 3; j++) { ra[i*3+j] = a[i*4+j] / sa[i]; rb[i*3+j] = b[i*4+j] / sb[i]; }
    }
    if ((det3(ra) > 0) != (det3(rb) > 0)) goto elementwise;
    {
        float qa[4], qb[4], q[4], r[9];
        mat3_to_quat(ra, qa); mat3_to_quat(rb, qb);
        float d = qa[0]*qb[0] + qa[1]*qb[1] + qa[2]*qb[2] + qa[3]*qb[3];
        if (d < 0) { d = -d; for (int i = 0; i < 4; i++) qb[i] = -qb[i]; }
        if (d > 1.f) d = 1.f;
        float ang = 2.f * acosf(d) * 57.29578f;
        if (ang > (float)cfg.maxRotDeg) {               /* too fast: keep current rotation */
            st.rejectRot++;
            memcpy(r, rb, sizeof r);
        } else {
            float n = 0;
            for (int i = 0; i < 4; i++) { q[i] = qa[i] + (qb[i] - qa[i]) * t; n += q[i]*q[i]; }
            n = 1.f / sqrtf(n);
            for (int i = 0; i < 4; i++) q[i] *= n;
            quat_to_mat3(q, r);
        }
        for (int i = 0; i < 3; i++) {
            float s = sa[i] + (sb[i] - sa[i]) * t;
            for (int j = 0; j < 3; j++) o->m[i*4+j] = r[i*3+j] * s;
            o->m[i*4+3] = 0.f;
        }
        o->m[12] = a[12] + dx * t; o->m[13] = a[13] + dy * t; o->m[14] = a[14] + dz * t; o->m[15] = 1.f;
        st.interpObj++;
        return o->m;
    }
elementwise:
    for (int i = 0; i < 16; i++) o->m[i] = a[i] + (b[i] - a[i]) * t;
    st.interpObj++;
    return o->m;
}

/* Returns the pointer the engine should read instead of p. */
static const float* subst(const float* p)
{
    uintptr_t k = (uintptr_t)p;
    if (!k) return p;
    if (on_stack(k)) { st.rejStack++; return p; }
    if (in_camera(k)) { st.rejCam++; return p; }
    Entry* e = tbl_get(k, 1);
    if (!e) return p;
    if (e->isVolatile || e->written) { st.volObj++; return p; }

    if (e->curTick == g_tick) {
        if (memcmp(e->cur, p, 64) != 0) { e->isVolatile = 1; st.volObj++; return p; }
    } else {
        memcpy(e->prev, e->cur, 64);
        e->prevTick = e->curTick;
        memcpy(e->cur, p, 64);
        e->curTick = g_tick;
    }
    e->lastSeen = g_tick;
    if (e->prevTick != g_tick - 1 || g_alpha >= 0.999) { st.passObj++; return p; }
    if (memcmp(e->prev, e->cur, 64) == 0) { st.passObj++; return p; }
    return interp_matrix(e, p);
}

static void mark_written(const void* p)
{
    uintptr_t k = (uintptr_t)p;
    if (!k || on_stack(k) || in_camera(k)) return;
    Entry* e = tbl_get(k, 1);
    if (e) e->written = 1;
}

static int obj_hooks_live(void)
{
    if (!g_inRender) { st.hkOutside++; return 0; }
    if (GetCurrentThreadId() != g_mainThread) { st.hkOtherThread++; return 0; }
    st.hkMainRender++;
    return g_interpOn && cfg.interp && cfg.interpObjects;
}

__attribute__((used)) void* __cdecl hkMul_c(float* out, const float* a, const float* b)
{
    if (obj_hooks_live()) {
        a = subst(a); b = subst(b);
        void* r = oMul(out, a, b);
        mark_written(out);
        return r;
    }
    return oMul(out, a, b);
}

__attribute__((used)) void* __cdecl hkCopy_c(float* self, void* ret, const float* src)
{
    if (obj_hooks_live()) {
        src = subst(src);
        void* r = oCopy(self, ret, src);
        mark_written(self);
        return r;
    }
    return oCopy(self, ret, src);
}

/* The engine was built with whole-program optimisation: some callers keep live
 * values in EDX (and ECX) across calls to these helpers, because the original
 * functions never touch them. These stubs preserve ECX/EDX around the C hooks. */
void hkMul_entry(void);
void hkCopy_entry(void);
__asm__(
    ".intel_syntax noprefix\n"
    ".globl _hkMul_entry\n"
    "_hkMul_entry:\n"
    "    push ecx\n"
    "    push edx\n"
    "    push dword ptr [esp+20]\n"      /* b   */
    "    push dword ptr [esp+20]\n"      /* a   */
    "    push dword ptr [esp+20]\n"      /* out */
    "    call _hkMul_c\n"
    "    add esp, 12\n"
    "    pop edx\n"
    "    pop ecx\n"
    "    ret\n"
    ".globl _hkCopy_entry\n"
    "_hkCopy_entry:\n"
    "    push edx\n"
    "    push ecx\n"
    "    push dword ptr [esp+16]\n"      /* src    */
    "    push dword ptr [esp+16]\n"      /* retbuf */
    "    push dword ptr [esp+8]\n"       /* this   */
    "    call _hkCopy_c\n"
    "    add esp, 12\n"
    "    pop ecx\n"
    "    pop edx\n"
    "    ret 8\n"
    ".att_syntax prefix\n");

/* ---------------------------------------------------------------- camera */
static void cam_snapshot(void)
{
    void* cam = *(void**)VA_G_CAMERA;
    g_camPrev = g_camCur;
    g_camCur.cam = cam; g_camCur.tick = g_tick; g_camCur.valid = cam != NULL;
    if (cam) memcpy(g_camCur.hdr, cam, sizeof g_camCur.hdr);

    if (g_camPrev.valid && g_camCur.valid && g_camPrev.cam == g_camCur.cam) {
        const float *a = g_camPrev.hdr, *b = g_camCur.hdr;
        double d = sqrt((b[0]-a[0])*(b[0]-a[0]) + (b[1]-a[1])*(b[1]-a[1]) + (b[2]-a[2])*(b[2]-a[2]));
        double lim = cfg.minJump; if (cfg.jumpFactor * g_camSpeed > lim) lim = cfg.jumpFactor * g_camSpeed;
        if (d <= lim) {                       /* accepted movement: update speed estimate */
            g_camSpeed *= 0.995;
            if (d > g_camSpeed) g_camSpeed = d;
        }
        if (d > st.maxCamStep) st.maxCamStep = d;
        /* objects may move faster than the camera (oncoming traffic etc.) */
        g_jumpLimit = cfg.minJump; if (cfg.jumpFactor * 1.5 * g_camSpeed > g_jumpLimit) g_jumpLimit = cfg.jumpFactor * 1.5 * g_camSpeed;
    }
}

static void v3sub(float* o, const float* a, const float* b) { o[0]=a[0]-b[0]; o[1]=a[1]-b[1]; o[2]=a[2]-b[2]; }
static float v3len(const float* a) { return sqrtf(a[0]*a[0]+a[1]*a[1]+a[2]*a[2]); }

/* returns 1 if the camera header was replaced */
static int cam_apply_interp(float saved[CAMERA_HDR_FLOATS])
{
    float* cam = *(float**)VA_G_CAMERA;
    if (!cam || !g_camPrev.valid || !g_camCur.valid) return 0;
    if (g_camCur.cam != cam || g_camPrev.cam != cam) return 0;
    if (g_camCur.tick != g_tick || g_camPrev.tick != g_tick - 1) return 0;
    if (memcmp(cam, g_camCur.hdr, sizeof g_camCur.hdr) != 0) return 0;   /* changed outside logic */
    if (g_alpha >= 0.999) return 0;

    const float *a = g_camPrev.hdr, *b = g_camCur.hdr;
    float dEye[3]; v3sub(dEye, b, a);
    double lim = cfg.minJump; if (cfg.jumpFactor * g_camSpeed > lim) lim = cfg.jumpFactor * g_camSpeed;
    if (v3len(dEye) > lim) { st.camCut++; return 0; }
    float va[3], vb[3]; v3sub(va, a + 3, a); v3sub(vb, b + 3, b);
    float la = v3len(va), lb = v3len(vb);
    if (la > 1e-6f && lb > 1e-6f) {
        float c = (va[0]*vb[0] + va[1]*vb[1] + va[2]*vb[2]) / (la * lb);
        if (c < cosf((float)cfg.camMaxAngleDeg * 0.0174533f)) { st.camCut++; return 0; }
    }
    memcpy(saved, cam, sizeof(float) * CAMERA_HDR_FLOATS);
    float t = (float)g_alpha;
    for (int i = 0; i < CAMERA_HDR_FLOATS; i++) cam[i] = a[i] + (b[i] - a[i]) * t;
    st.camInterp++;
    return 1;
}


/* ================================================================ diagnostics
 * 1) crash logger (vectored exception handler)
 * 2) render-state tracer (F6): finds game memory that is modified by a render
 *    pass alone (2nd render inside the same logic tick), then puts hardware
 *    write-watchpoints on it and logs the writing instructions.
 */
#define MAGIC_SETDR 0xE0F1B001u
static volatile DWORD g_pendDr[4], g_pendDr7;
static uintptr_t g_watchAddr[4]; static int g_watchN;
static struct { uint32_t eip, idx, count, lastVal; } g_hits[64]; static int g_nHits;
static int g_crashLogged;

static void log_stack(const CONTEXT* c)
{
    const uint32_t* sp = (const uint32_t*)c->Esp;
    char line[512]; int n = 0, found = 0;
    n += snprintf(line + n, sizeof line - n, "  stack ret-candidates:");
    for (int i = 0; i < 256 && found < 16; i++) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(sp + i, &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) break;
        uint32_t v = sp[i];
        if (v >= 0x401000 && v < 0x896000) { n += snprintf(line + n, sizeof line - n, " %08X", v); found++; }
    }
    logf_("%s", line);
}

static void apply_drs(CONTEXT* c)
{
    c->Dr0 = g_pendDr[0]; c->Dr1 = g_pendDr[1]; c->Dr2 = g_pendDr[2]; c->Dr3 = g_pendDr[3];
    c->Dr6 = 0; c->Dr7 = g_pendDr7;
    c->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
}

static LONG CALLBACK veh(EXCEPTION_POINTERS* ep)
{
    EXCEPTION_RECORD* r = ep->ExceptionRecord; CONTEXT* c = ep->ContextRecord;
    DWORD code = r->ExceptionCode;
    if (code == MAGIC_SETDR) { apply_drs(c); return EXCEPTION_CONTINUE_EXECUTION; }
    if (code == EXCEPTION_SINGLE_STEP && (c->Dr6 & 0xF) && g_watchN) {
        for (int i = 0; i < 4; i++) if (c->Dr6 & (1u << i)) {
            int k;
            for (k = 0; k < g_nHits; k++) if (g_hits[k].eip == c->Eip && g_hits[k].idx == (uint32_t)i) break;
            if (k == g_nHits && g_nHits < 64) { g_hits[k].eip = c->Eip; g_hits[k].idx = i; g_hits[k].count = 0; g_nHits++; }
            if (k < 64) { g_hits[k].count++; g_hits[k].lastVal = *(volatile uint32_t*)g_watchAddr[i]; }
        }
        c->Dr6 = 0;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if ((code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION ||
         code == EXCEPTION_INT_DIVIDE_BY_ZERO || code == EXCEPTION_STACK_OVERFLOW ||
         code == EXCEPTION_PRIV_INSTRUCTION) && g_crashLogged < 12) {
        g_crashLogged++;
        logf_("EXCEPTION %08X at EIP=%08X addr=%08X (%s) thread=%lu main=%lu inRender=%d tick=%u",
              (unsigned)code, (unsigned)c->Eip,
              r->NumberParameters > 1 ? (unsigned)r->ExceptionInformation[1] : 0,
              r->NumberParameters > 0 ? (r->ExceptionInformation[0] == 1 ? "write" : r->ExceptionInformation[0] == 8 ? "exec" : "read") : "-",
              GetCurrentThreadId(), g_mainThread, g_inRender, g_tick);
        logf_("  EAX=%08lX EBX=%08lX ECX=%08lX EDX=%08lX ESI=%08lX EDI=%08lX EBP=%08lX ESP=%08lX",
              c->Eax, c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
        HMODULE m = NULL; char mod[MAX_PATH] = "?";
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)c->Eip, &m))
            { GetModuleFileNameA(m, mod, MAX_PATH); }
        logf_("  module=%s base=%08X", mod, (unsigned)(uintptr_t)m);
        log_stack(c);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static void set_watch(int n, const uintptr_t* a)
{
    DWORD dr7 = 0;
    for (int i = 0; i < 4; i++) {
        g_pendDr[i] = i < n ? (DWORD)a[i] : 0;
        if (i < n) dr7 |= (1u << (i * 2)) | (1u << (16 + i * 4)) | (3u << (18 + i * 4)); /* local, write, 4 bytes */
    }
    g_pendDr7 = dr7;
    RaiseException(MAGIC_SETDR, 0, 0, NULL);
}

/* ---- render-state tracer */
typedef struct { uint8_t* p; uint32_t n; uint32_t first; } DBlk;
static DBlk*     g_dblk; static uint32_t g_ndblk, g_nchunk;
static uint32_t *g_hA, *g_hB, *g_hC; static uint8_t* g_hits3;
static int g_diag, g_diagSample, g_diagRetry; static uint32_t g_diagTick;
static uintptr_t* g_cand; static uint32_t g_ncand;
static uint32_t *g_candB, *g_candC;
static int g_watchFrames;
static HANDLE g_crtHeap;

static void diag_free(void)
{
    if (g_dblk) VirtualFree(g_dblk, 0, MEM_RELEASE);
    if (g_hA) VirtualFree(g_hA, 0, MEM_RELEASE);
    if (g_cand) VirtualFree(g_cand, 0, MEM_RELEASE);
    g_dblk = NULL; g_hA = g_hB = g_hC = NULL; g_hits3 = NULL; g_cand = NULL; g_candB = g_candC = NULL;
}

static int diag_build(void)
{
    if (!g_crtHeap) {
        typedef intptr_t (__cdecl *GH)(void);
        HMODULE crt = GetModuleHandleA("msvcr100.dll");
        GH gh = crt ? (GH)GetProcAddress(crt, "_get_heap_handle") : NULL;
        g_crtHeap = gh ? (HANDLE)gh() : GetProcessHeap();
    }
    uint32_t cap = 1u << 20;
    g_dblk = (DBlk*)VirtualAlloc(NULL, sizeof(DBlk) * cap, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_dblk) return 0;
    g_ndblk = 0; g_nchunk = 0;
    /* Main.exe .data/.bss */
    g_dblk[g_ndblk].p = (uint8_t*)0x00A1C000; g_dblk[g_ndblk].n = 0x17A8FC; g_dblk[g_ndblk].first = 0;
    g_nchunk += (0x17A8FC + 63) / 64; g_ndblk++;
    PROCESS_HEAP_ENTRY e; memset(&e, 0, sizeof e);
    if (!HeapLock(g_crtHeap)) return 0;
    while (HeapWalk(g_crtHeap, &e) && g_ndblk < cap) {
        if (!(e.wFlags & PROCESS_HEAP_ENTRY_BUSY) || e.cbData < 4) continue;
        g_dblk[g_ndblk].p = (uint8_t*)e.lpData; g_dblk[g_ndblk].n = e.cbData; g_dblk[g_ndblk].first = g_nchunk;
        g_nchunk += (e.cbData + 63) / 64; g_ndblk++;
    }
    HeapUnlock(g_crtHeap);
    size_t bytes = (size_t)g_nchunk * 13;
    g_hA = (uint32_t*)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_hA) { logf_("TRACE: out of memory (%u chunks)", g_nchunk); return 0; }
    g_hB = g_hA + g_nchunk; g_hC = g_hB + g_nchunk; g_hits3 = (uint8_t*)(g_hC + g_nchunk);
    logf_("TRACE: scanning %u blocks, %u chunks (%.1f MB), heap=%p", g_ndblk, g_nchunk, g_nchunk * 64.0 / 1048576, g_crtHeap);
    return 1;
}

static uintptr_t g_qb, g_qe; static int g_qok;
static int readable(uintptr_t p, uint32_t n)
{
    uintptr_t end = p + n;
    while (p < end) {
        if (!(p >= g_qb && p < g_qe)) {
            MEMORY_BASIC_INFORMATION m;
            if (!VirtualQuery((void*)p, &m, sizeof m)) return 0;
            g_qb = (uintptr_t)m.BaseAddress; g_qe = g_qb + m.RegionSize;
            g_qok = m.State == MEM_COMMIT && !(m.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                    (m.Protect & (PAGE_READWRITE | PAGE_READONLY | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
        }
        if (!g_qok) return 0;
        p = g_qe;
    }
    return 1;
}

static void diag_hash(uint32_t* out)
{
    g_qb = g_qe = 0;
    HeapLock(g_crtHeap);
    for (uint32_t b = 0; b < g_ndblk; b++) {
        const uint8_t* p = g_dblk[b].p; uint32_t n = g_dblk[b].n, k = g_dblk[b].first;
        if (!readable((uintptr_t)p, n)) {
            for (uint32_t off = 0; off < n; off += 64, k++) out[k] = 0xFFFFFFFFu ^ k ^ (uint32_t)(uintptr_t)out;
            continue;
        }
        for (uint32_t off = 0; off < n; off += 64, k++) {
            uint32_t len = n - off < 64 ? n - off : 64, h = 2166136261u;
            const uint32_t* w = (const uint32_t*)(p + off);
            uint32_t nw = len / 4;
            for (uint32_t i = 0; i < nw; i++) h = (h ^ w[i]) * 16777619u;
            out[k] = h;
        }
    }
    HeapUnlock(g_crtHeap);
}

static DBlk* blk_of(uintptr_t a)
{
    for (uint32_t b = 0; b < g_ndblk; b++)
        if (a >= (uintptr_t)g_dblk[b].p && a < (uintptr_t)g_dblk[b].p + g_dblk[b].n) return &g_dblk[b];
    return NULL;
}

static void diag_collect_candidates(void)
{
    uint32_t maxc = 2048;
    g_cand = (uintptr_t*)VirtualAlloc(NULL, maxc * 12, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    g_candB = (uint32_t*)(g_cand + maxc); g_candC = g_candB + maxc; g_ncand = 0;
    uint32_t nchunks = 0;
    for (uint32_t b = 0; b < g_ndblk; b++) {
        uint32_t k = g_dblk[b].first;
        for (uint32_t off = 0; off < g_dblk[b].n; off += 64, k++) {
            if (g_hits3[k] < 3) continue;
            nchunks++;
            for (uint32_t o = off; o < off + 64 && o + 4 <= g_dblk[b].n && g_ncand < maxc; o += 4)
                g_cand[g_ncand++] = (uintptr_t)g_dblk[b].p + o;
        }
    }
    logf_("TRACE: %u chunks changed by every 2nd-render sample (%u dwords tracked)", nchunks, g_ncand);
}

static int small_int(uint32_t v) { return (int32_t)v > -100000 && (int32_t)v < 100000; }

static void diag_detail_and_pick(void)
{
    uintptr_t pick[4]; int np = 0, lines = 0;
    for (uint32_t i = 0; i < g_ncand; i++) {
        if (g_candB[i] == g_candC[i]) continue;
        DBlk* b = blk_of(g_cand[i]);
        float fb, fc; memcpy(&fb, &g_candB[i], 4); memcpy(&fc, &g_candC[i], 4);
        if (lines < 400) {
            logf_("TRACE: %08X (block %08X+%05X size %u): %08X -> %08X  (int %d -> %d, float %g -> %g)",
                  (unsigned)g_cand[i], b ? (unsigned)(uintptr_t)b->p : 0, b ? (unsigned)(g_cand[i] - (uintptr_t)b->p) : 0,
                  b ? b->n : 0, g_candB[i], g_candC[i], (int)g_candB[i], (int)g_candC[i], fb, fc);
            lines++;
        }
        if (np < 4 && small_int(g_candB[i]) && small_int(g_candC[i])) pick[np++] = g_cand[i];
    }
    for (uint32_t i = 0; i < g_ncand && np < 4; i++)
        if (g_candB[i] != g_candC[i]) {
            int dup = 0; for (int j = 0; j < np; j++) dup |= pick[j] == g_cand[i];
            if (!dup) pick[np++] = g_cand[i];
        }
    g_watchN = np; memcpy(g_watchAddr, pick, sizeof(uintptr_t) * np); g_nHits = 0;
    for (int i = 0; i < np; i++) logf_("TRACE: watch[%d] = %08X", i, (unsigned)pick[i]);
}

/* called at render start / end; returns 1 if interpolation must be suppressed */
static void diag_pre_render(void)
{
    if (g_diag == 2 && g_tick == g_diagTick) diag_hash(g_hB);
    else if (g_diag == 2) {                                     /* a tick happened: retry */
        g_diag = 1;
        if (++g_diagRetry > 120) { logf_("TRACE: aborted - needs at least two renders per logic tick (fps > ~130)"); g_diag = 0; g_watchN = 0; diag_free(); }
    }
    if (g_diag == 4 && g_tick == g_diagTick)
        { g_qb = g_qe = 0; for (uint32_t i = 0; i < g_ncand; i++) g_candB[i] = readable(g_cand[i], 4) ? *(uint32_t*)g_cand[i] : 0xDEADDEADu; }
    else if (g_diag == 4) g_diag = 3;
    if (g_diag == 5 && g_watchN) set_watch(g_watchN, g_watchAddr);
}

static void diag_post_render(void)
{
    switch (g_diag) {
    case 1:
        diag_hash(g_hA); g_diagTick = g_tick; g_diag = 2; break;
    case 2:
        diag_hash(g_hC);
        for (uint32_t k = 0; k < g_nchunk; k++)
            if (g_hB[k] != g_hC[k] && g_hA[k] == g_hB[k]) { if (g_hits3[k] < 255) g_hits3[k]++; }
        if (++g_diagSample < 3) g_diag = 1;
        else { diag_collect_candidates(); g_diag = g_ncand ? 3 : 0; if (!g_ncand) { logf_("TRACE: nothing found"); diag_free(); } }
        break;
    case 3:
        g_diagTick = g_tick; g_diag = 4; break;
    case 4:
        g_qb = g_qe = 0;
        for (uint32_t i = 0; i < g_ncand; i++) g_candC[i] = readable(g_cand[i], 4) ? *(uint32_t*)g_cand[i] : 0xDEADDEADu;
        diag_detail_and_pick();
        g_diag = g_watchN ? 5 : 0; g_watchFrames = 0;
        if (!g_watchN) diag_free();
        break;
    case 5: {
        uintptr_t none[4] = { 0 }; set_watch(0, none);
        if (++g_watchFrames >= 240) {
            logf_("TRACE: writers during render (EIP is the instruction AFTER the write):");
            for (int i = 0; i < g_nHits; i++)
                logf_("TRACE:   watch[%u] %08X  EIP=%08X  hits=%u  lastVal=%08X",
                      g_hits[i].idx, (unsigned)g_watchAddr[g_hits[i].idx], g_hits[i].eip, g_hits[i].count, g_hits[i].lastVal);
            if (!g_nHits) logf_("TRACE:   (no writes on the main thread during render)");
            g_watchN = 0; g_diag = 0; diag_free();
            logf_("TRACE: done");
        }
        break; }
    }
}

static void diag_start(void)
{
    if (g_diag) return;
    diag_free();
    if (!diag_build()) { diag_free(); return; }
    g_diagSample = 0; g_diagRetry = 0; g_diag = 1;
    logf_("TRACE: started (interpolation suppressed while tracing)");
}


/* ================================================================ draw-call diff
 * Compares the D3D10 draw calls issued by the 1st and the 2nd render inside the
 * same logic tick, grouped by the calling site in Main.exe.
 */
typedef void (__stdcall *PFN_DrawIndexed)(void*, UINT, UINT, INT);
typedef void (__stdcall *PFN_Draw)(void*, UINT, UINT);
typedef void (__stdcall *PFN_DrawIndexedInst)(void*, UINT, UINT, UINT, INT, UINT);
typedef void (__stdcall *PFN_DrawInst)(void*, UINT, UINT, UINT, UINT);
typedef struct { void** vt; void* o[16]; } VTHook;
static VTHook g_vth[8]; static int g_nvth;
static void* vt_orig(void* dev, int idx)
{
    void** vt = *(void***)dev;
    for (int i = 0; i < g_nvth; i++) if (g_vth[i].vt == vt) return g_vth[i].o[idx];
    return g_nvth ? g_vth[0].o[idx] : NULL;
}
static uint32_t g_ddRenderDraws, g_ddSeq[16]; static int g_ddSeqN; static uint32_t g_ddSeqTick[16];
static int g_ddArmed, g_ddSlot = -1, g_ddPairs, g_ddHooked;
static uint32_t g_ddTick;
#define DD_SIZE 2048
typedef struct { uint32_t site; uint32_t cnt[2], prims[2]; } DDEnt;
static DDEnt g_ddTmp[DD_SIZE], g_ddSum[DD_SIZE];
static uint32_t g_ddTot[2];

static int is_call_ret(uint32_t v)
{
    const uint8_t* p = (const uint8_t*)v;
    return p[-5] == 0xE8 || p[-2] == 0xFF || p[-3] == 0xFF || p[-6] == 0xFF;
}

static uint32_t g_ddRaw[2], g_ddNoSite[2], g_ddFirstForeign;
static uint32_t dd_site(const uint32_t* sp)
{
    /* sp[-1] is the return address of the hooked Draw call */
    if (sp[-1] >= 0x401010 && sp[-1] < 0x896000) return sp[-1];
    if (!g_ddFirstForeign) g_ddFirstForeign = sp[-1];
    for (int i = 0; i < 200; i++) {
        uint32_t v = sp[i];
        if (v >= 0x401010 && v < 0x896000 && is_call_ret(v)) return v;
    }
    return 0;
}

static DDEnt* dd_get(DDEnt* t, uint32_t site)
{
    uint32_t h = (site * 2654435761u) >> 21;
    for (uint32_t i = 0; i < DD_SIZE; i++) {
        DDEnt* e = &t[(h + i) & (DD_SIZE - 1)];
        if (e->site == site) return e;
        if (!e->site) { e->site = site; return e; }
    }
    return NULL;
}

static void dd_rec(const uint32_t* args, uint32_t prims)
{
    if (g_ddSlot < 0) return;
    if (GetCurrentThreadId() != g_mainThread) return;
    g_ddRaw[g_ddSlot]++;
    uint32_t site = dd_site(args);
    if (!site) { g_ddNoSite[g_ddSlot]++; return; }
    DDEnt* e = dd_get(g_ddTmp, site);
    if (e) { e->cnt[g_ddSlot]++; e->prims[g_ddSlot] += prims; }
}

static void __stdcall hkDrawIndexed(void* d, UINT c, UINT s0, INT b) { g_ddRenderDraws++; dd_rec((const uint32_t*)&d, c); ((PFN_DrawIndexed)vt_orig(d, 8))(d, c, s0, b); }
static void __stdcall hkDraw(void* d, UINT c, UINT s0) { g_ddRenderDraws++; dd_rec((const uint32_t*)&d, c); ((PFN_Draw)vt_orig(d, 9))(d, c, s0); }
static void __stdcall hkDrawIndexedInst(void* d, UINT c, UINT n, UINT s0, INT b, UINT si) { g_ddRenderDraws++; dd_rec((const uint32_t*)&d, c * n); ((PFN_DrawIndexedInst)vt_orig(d, 14))(d, c, n, s0, b, si); }
static void __stdcall hkDrawInst(void* d, UINT c, UINT n, UINT s0, UINT si) { g_ddRenderDraws++; dd_rec((const uint32_t*)&d, c * n); ((PFN_DrawInst)vt_orig(d, 15))(d, c, n, s0, si); }

static void dd_hook_vt(void* dev, const char* what)
{
    if (!dev) return;
    void** vt = *(void***)dev;
    for (int i = 0; i < g_nvth; i++) if (g_vth[i].vt == vt) return;
    if (g_nvth >= 8) return;
    if (vt[9] == (void*)hkDraw) return;           /* already ours */
    DWORD old;
    if (!VirtualProtect(vt, 16 * sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) { logf_("DRAWDIFF: cannot hook %s %p", what, dev); return; }
    VTHook* h = &g_vth[g_nvth];
    h->vt = vt; for (int i = 0; i < 16; i++) h->o[i] = vt[i];
    g_nvth++;
    vt[8] = (void*)hkDrawIndexed; vt[9] = (void*)hkDraw; vt[14] = (void*)hkDrawIndexedInst; vt[15] = (void*)hkDrawInst;
    VirtualProtect(vt, 16 * sizeof(void*), old, &old);
    g_ddHooked = 1;
    logf_("DRAWDIFF: hooked %s %p vtable %p (Draw impl %p)", what, dev, vt, h->o[9]);
}
static void dd_hook_device(void* dev)
{
    dd_hook_vt(dev, "render-callback device");
    dd_hook_vt(*(void**)0x00A44714, "game device [A44714]");
}

static void dd_report(void)
{
    logf_("DRAWDIFF: %d tick(s) compared. draw calls (with site) 1st=%u 2nd=%u | raw 1st=%u 2nd=%u | no-site 1st=%u 2nd=%u | first foreign ret=%08X",
          g_ddPairs, g_ddTot[0], g_ddTot[1], g_ddRaw[0], g_ddRaw[1], g_ddNoSite[0], g_ddNoSite[1], g_ddFirstForeign);
    int lines = 0;
    for (int pass = 0; pass < 2; pass++) {
        if (pass == 1) logf_("DRAWDIFF: sites with identical counts (top 40 by calls):");
        for (uint32_t k = 0; k < DD_SIZE && lines < 160; k++) {
            DDEnt* e = &g_ddSum[k];
            if (!e->site) continue;
            int differs = e->cnt[0] != e->cnt[1] || e->prims[0] != e->prims[1];
            if (pass == 0 && differs) {
                logf_("DRAWDIFF: DIFF site=%08X  calls %u -> %u   prims %u -> %u", e->site, e->cnt[0], e->cnt[1], e->prims[0], e->prims[1]);
                lines++;
            }
            if (pass == 1 && !differs && lines < 200 && e->cnt[0] >= (uint32_t)g_ddPairs) {
                logf_("DRAWDIFF: same site=%08X  calls %u  prims %u", e->site, e->cnt[0], e->prims[0]);
                lines++;
            }
        }
    }
    logf_("DRAWDIFF: done");
}

static void dd_pre_render(void* dev)
{
    g_ddRenderDraws = 0;
    if (!g_ddArmed) return;
    dd_hook_device(dev);
    if (g_ddHooked != 1) { g_ddArmed = 0; return; }
    if (g_tick != g_lastRenderTick) {          /* first render of a tick */
        memset(g_ddTmp, 0, sizeof g_ddTmp);
        g_ddSlot = 0; g_ddTick = g_tick;
    } else if (g_ddSlot == 0 && g_tick == g_ddTick) {
        g_ddSlot = 1;
    } else g_ddSlot = -1;
}

static void dd_post_render(void)
{
    if (!g_ddArmed) return;
    if (g_ddSeqN < 16) { g_ddSeqTick[g_ddSeqN] = g_tick; g_ddSeq[g_ddSeqN++] = g_ddRenderDraws; }
    if (g_ddSeqN == 16) {
        char b[600]; int n = 0;
        for (int i = 0; i < 16; i++) n += snprintf(b + n, sizeof b - n, " t%u:%u", g_ddSeqTick[i], g_ddSeq[i]);
        logf_("DRAWDIFF: draws per render (tick:count):%s", b);
        g_ddSeqN = 17;
    }
    if (g_ddSlot == 1) {
        for (uint32_t k = 0; k < DD_SIZE; k++) {
            DDEnt* t = &g_ddTmp[k]; if (!t->site) continue;
            DDEnt* e = dd_get(g_ddSum, t->site);
            if (!e) continue;
            for (int j = 0; j < 2; j++) { e->cnt[j] += t->cnt[j]; e->prims[j] += t->prims[j]; g_ddTot[j] += t->cnt[j]; }
        }
        if (++g_ddPairs >= 30) { dd_report(); g_ddArmed = 0; }
        g_ddSlot = -1;
    } else if (g_ddSlot == 0) {
        /* keep slot 0 data until the 2nd render of the same tick */
    }
}


/* ================================================================ effect-state replay
 * Every ID3D10Effect the game creates is recorded. At the start of the first render
 * of a logic tick all effect variables (numeric values + bound textures) are saved;
 * extra renders of the same tick start from those values again.
 */
#define IAT_CREATE_FX_FILE 0x00897900
#define IAT_CREATE_FX_MEM  0x0089790C
typedef struct {
    ID3D10EffectVariable* v; ID3D10EffectShaderResourceVariable* srv;
    uint32_t size; uint8_t* snap; ID3D10ShaderResourceView* snapSrv;
    char name[48]; int fx; uint32_t diffCount;
} FxVar;
typedef struct { ID3D10Effect* e; char file[64]; int alive; } FxEff;
static FxEff  g_fx[256];  static int g_nfx;
static FxVar* g_fv;       static int g_nfv, g_capfv;
static int g_fxSnapValid, g_fxDiag, g_fxDiagPairs; static uint32_t g_fxDiagTick;
static uint32_t g_fxRestored;
static CRITICAL_SECTION g_fxCs;
typedef HRESULT (WINAPI *PFN_FxMem)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, UINT, UINT, ID3D10Device*, void*, void*, ID3D10Effect**, void**, HRESULT*);
typedef HRESULT (WINAPI *PFN_FxFile)(LPCWSTR, const void*, void*, LPCSTR, UINT, UINT, ID3D10Device*, void*, void*, ID3D10Effect**, void**, HRESULT*);
static PFN_FxMem oFxMem; static PFN_FxFile oFxFile;

static void fx_register_locked(ID3D10Effect* e, const char* file);
static void fx_register(ID3D10Effect* e, const char* file)
{
    EnterCriticalSection(&g_fxCs);
    fx_register_locked(e, file);
    LeaveCriticalSection(&g_fxCs);
}
static void fx_register_locked(ID3D10Effect* e, const char* file)
{
    if (!e || g_nfx >= 256) return;
    for (int i = 0; i < g_nfx; i++) if (g_fx[i].e == e) return;
    e->lpVtbl->AddRef(e);
    int fi = g_nfx++;
    g_fx[fi].e = e; g_fx[fi].alive = 1;
    snprintf(g_fx[fi].file, sizeof g_fx[fi].file, "%s", file ? file : "?");
    D3D10_EFFECT_DESC ed;
    if (FAILED(e->lpVtbl->GetDesc(e, &ed))) return;
    int added = 0;
    for (UINT i = 0; i < ed.GlobalVariables; i++) {
        ID3D10EffectVariable* v = e->lpVtbl->GetVariableByIndex(e, i);
        if (!v || !v->lpVtbl->IsValid(v)) continue;
        D3D10_EFFECT_VARIABLE_DESC vd; D3D10_EFFECT_TYPE_DESC td;
        if (FAILED(v->lpVtbl->GetDesc(v, &vd))) continue;
        ID3D10EffectType* t = v->lpVtbl->GetType(v);
        if (!t || FAILED(t->lpVtbl->GetDesc(t, &td))) continue;
        FxVar fv; memset(&fv, 0, sizeof fv);
        fv.v = v; fv.fx = fi;
        snprintf(fv.name, sizeof fv.name, "%s", vd.Name ? vd.Name : "?");
        if (td.Class == D3D10_SVC_OBJECT) {
            ID3D10EffectShaderResourceVariable* sv = v->lpVtbl->AsShaderResource(v);
            if (!sv || !sv->lpVtbl->IsValid(sv) || td.Elements > 1) continue;
            fv.srv = sv;
        } else {
            uint32_t sz = td.UnpackedSize ? td.UnpackedSize : td.PackedSize;
            if (!sz || sz > 65536) continue;
            fv.size = sz;
            fv.snap = (uint8_t*)malloc(sz);
            if (!fv.snap) continue;
            if (FAILED(v->lpVtbl->GetRawValue(v, fv.snap, 0, sz))) {
                uint32_t sz2 = td.PackedSize;
                if (sz2 && sz2 < sz && SUCCEEDED(v->lpVtbl->GetRawValue(v, fv.snap, 0, sz2))) fv.size = sz2;
                else { free(fv.snap); continue; }
            }
        }
        if (g_nfv == g_capfv) {
            int nc = g_capfv ? g_capfv * 2 : 1024;
            FxVar* nv = (FxVar*)realloc(g_fv, sizeof(FxVar) * nc);
            if (!nv) { free(fv.snap); return; }
            g_fv = nv; g_capfv = nc;
        }
        g_fv[g_nfv++] = fv; added++;
    }
    logf_("FX: effect %p '%s' registered (%u globals, %d tracked)", e, g_fx[fi].file, ed.GlobalVariables, added);
}

static HRESULT WINAPI hkFxMem(LPCVOID d, SIZE_T n, LPCSTR src, const void* m, void* inc, LPCSTR prof, UINT hf, UINT ff,
                              ID3D10Device* dev, void* pool, void* pump, ID3D10Effect** pe, void** err, HRESULT* phr)
{
    HRESULT hr = oFxMem(d, n, src, m, inc, prof, hf, ff, dev, pool, pump, pe, err, phr);
    if (SUCCEEDED(hr) && pe && *pe && !pump) fx_register(*pe, src);
    return hr;
}
static HRESULT WINAPI hkFxFile(LPCWSTR fn, const void* m, void* inc, LPCSTR prof, UINT hf, UINT ff,
                               ID3D10Device* dev, void* pool, void* pump, ID3D10Effect** pe, void** err, HRESULT* phr)
{
    HRESULT hr = oFxFile(fn, m, inc, prof, hf, ff, dev, pool, pump, pe, err, phr);
    if (SUCCEEDED(hr) && pe && *pe && !pump) {
        char a[64] = "?"; if (fn) WideCharToMultiByte(CP_ACP, 0, fn, -1, a, sizeof a, NULL, NULL);
        fx_register(*pe, a);
    }
    return hr;
}

static void fx_install(void)
{
    void** a = (void**)IAT_CREATE_FX_MEM; void** b = (void**)IAT_CREATE_FX_FILE;
    DWORD old;
    if (!VirtualProtect((void*)IAT_CREATE_FX_FILE, 16, PAGE_READWRITE, &old)) { logf_("FX: IAT patch failed"); return; }
    InitializeCriticalSection(&g_fxCs);
    oFxMem = (PFN_FxMem)*a; oFxFile = (PFN_FxFile)*b;
    *a = (void*)hkFxMem; *b = (void*)hkFxFile;
    VirtualProtect((void*)IAT_CREATE_FX_FILE, 16, old, &old);
    logf_("FX: effect creation hooked");
}

/* drop effects whose only remaining reference is ours */
static void fx_gc(void)
{
    for (int i = 0; i < g_nfx; i++) {
        if (!g_fx[i].alive) continue;
        ID3D10Effect* e = g_fx[i].e;
        e->lpVtbl->AddRef(e);
        if (e->lpVtbl->Release(e) == 1) {
            g_fx[i].alive = 0;
            for (int k = 0; k < g_nfv; k++) if (g_fv[k].fx == i) {
                if (g_fv[k].snapSrv) { g_fv[k].snapSrv->lpVtbl->Release(g_fv[k].snapSrv); g_fv[k].snapSrv = NULL; }
            }
            e->lpVtbl->Release(e);
        }
    }
}

static void fx_snapshot(void)
{
    static uint32_t gcTick;
    if (++gcTick % 60 == 0) fx_gc();
    for (int k = 0; k < g_nfv; k++) {
        FxVar* f = &g_fv[k];
        if (!g_fx[f->fx].alive) continue;
        if (f->srv) {
            ID3D10ShaderResourceView* r = NULL;
            f->srv->lpVtbl->GetResource(f->srv, &r);
            if (f->snapSrv) f->snapSrv->lpVtbl->Release(f->snapSrv);
            f->snapSrv = r;
        } else f->v->lpVtbl->GetRawValue(f->v, f->snap, 0, f->size);
    }
    g_fxSnapValid = 1;
}

/* compare (and optionally restore) current values against the snapshot */
static void fx_restore(int diagOnly)
{
    uint8_t buf[4096];
    for (int k = 0; k < g_nfv; k++) {
        FxVar* f = &g_fv[k];
        if (!g_fx[f->fx].alive) continue;
        if (f->srv) {
            ID3D10ShaderResourceView* r = NULL;
            f->srv->lpVtbl->GetResource(f->srv, &r);
            if (r != f->snapSrv) {
                if (diagOnly) f->diffCount++;
                else { f->srv->lpVtbl->SetResource(f->srv, f->snapSrv); g_fxRestored++; }
            }
            if (r) r->lpVtbl->Release(r);
        } else {
            uint8_t* cur = f->size <= sizeof buf ? buf : (uint8_t*)malloc(f->size);
            if (!cur) continue;
            if (SUCCEEDED(f->v->lpVtbl->GetRawValue(f->v, cur, 0, f->size)) && memcmp(cur, f->snap, f->size)) {
                if (diagOnly) f->diffCount++;
                else { f->v->lpVtbl->SetRawValue(f->v, f->snap, 0, f->size); g_fxRestored++; }
            }
            if (cur != buf) free(cur);
        }
    }
}

static void fx_diag_report(void)
{
    logf_("FXDIFF: %d tick(s) compared, %d effects, %d variables tracked", g_fxDiagPairs, g_nfx, g_nfv);
    int n = 0;
    for (int k = 0; k < g_nfv && n < 150; k++) if (g_fv[k].diffCount) {
        logf_("FXDIFF: %-40s in %-32s differs in %u/%d ticks (size %u%s)", g_fv[k].name, g_fx[g_fv[k].fx].file,
              g_fv[k].diffCount, g_fxDiagPairs, g_fv[k].size, g_fv[k].srv ? ", texture" : "");
        n++;
    }
    if (!n) logf_("FXDIFF: no effect variable differs between the 1st and 2nd render of a tick");
    logf_("FXDIFF: done");
    for (int k = 0; k < g_nfv; k++) g_fv[k].diffCount = 0;
}

/* called before every render; firstOfTick = first render after a logic tick */
static void fx_pre_render_locked(int firstOfTick);
static void fx_pre_render(int firstOfTick)
{
    if (!oFxMem) return;
    EnterCriticalSection(&g_fxCs);
    fx_pre_render_locked(firstOfTick);
    LeaveCriticalSection(&g_fxCs);
}
static void fx_pre_render_locked(int firstOfTick)
{
    if (!g_nfv) return;
    if (firstOfTick) { fx_snapshot(); if (g_fxDiag == 2) g_fxDiag = 1; g_fxDiagTick = g_tick; if (g_fxDiag == 1) g_fxDiag = 2; return; }
    if (!g_fxSnapValid) return;
    if (g_fxDiag == 2 && g_tick == g_fxDiagTick) {
        fx_restore(1);
        g_fxDiag = 1;
        if (++g_fxDiagPairs >= 30) { fx_diag_report(); g_fxDiag = 0; }
    }
    if (cfg.fxReplay) fx_restore(0);
}





/* ================================================================ period-2 state tracer (F5)
 * In a tick whose render-frame counter is (8k+5) at tick start, compares game memory
 * at the START of the 1st, 2nd and 3rd render (after the replay restore). State that
 * toggles once per render shows up as: start1 == start3 != start2.
 */
static int g_t2, g_t2Watch;
static uint32_t g_t2Tick;
static uint32_t *g_t2A, *g_t2B;           /* hashes of start1, start2 */
static uintptr_t* g_t2Cand; static uint32_t g_t2NCand; static uint32_t *g_t2V1, *g_t2V2;

static int t2_target_tick(void)
{
    uint8_t* dm = *(uint8_t**)VA_G_DRAWMGR;
    return dm && ((*(int32_t*)(dm + 0x3A0)) & 7) == 5;
}

static void t2_start(void)
{
    if (g_t2 || g_diag) return;
    diag_free();
    if (!diag_build()) { diag_free(); return; }
    g_t2A = g_hA; g_t2B = g_hB;           /* reuse diag hash buffers (C buffer = start3) */
    g_t2 = 1;
    logf_("TRACE2: armed - waiting for a tick with frame counter 8k+5");
}

static void t2_cleanup(void)
{
    if (g_t2Cand) { VirtualFree(g_t2Cand, 0, MEM_RELEASE); g_t2Cand = NULL; }
    diag_free(); g_t2 = 0; g_t2Watch = 0; g_watchN = 0;
}

/* called at the start of every render, after the replay restore; slot = render index in tick */
static void t2_render_begin(int slot)
{
    if (!g_t2) return;
    if (slot == 0) {
        if (g_t2 == 2 || g_t2 == 4 || g_t2 == 6) g_t2--;            /* incomplete: retry */
        if (!t2_target_tick()) return;
        g_t2Tick = g_tick;
        if (g_t2 == 1) { diag_hash(g_t2A); g_t2 = 2; }
        else if (g_t2 == 3) { g_qb = g_qe = 0; for (uint32_t i = 0; i < g_t2NCand; i++) g_t2V1[i] = readable(g_t2Cand[i], 4) ? *(uint32_t*)g_t2Cand[i] : 0xDEADDEAD; g_t2 = 4; }
        else if (g_t2 == 5) { g_nHits = 0; set_watch(g_watchN, g_watchAddr); g_t2 = 6; g_t2Watch = 1; }
        return;
    }
    if (g_tick != g_t2Tick) return;
    if (g_t2 == 2 && slot == 1) { diag_hash(g_t2B); return; }
    if (g_t2 == 2 && slot == 2) {
        diag_hash(g_hC);
        uint32_t maxc = 4096; g_t2NCand = 0;
        g_t2Cand = (uintptr_t*)VirtualAlloc(NULL, maxc * 12, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        g_t2V1 = (uint32_t*)(g_t2Cand + maxc); g_t2V2 = g_t2V1 + maxc;
        uint32_t nch = 0;
        for (uint32_t b = 0; b < g_ndblk; b++) {
            uint32_t k = g_dblk[b].first;
            for (uint32_t off = 0; off < g_dblk[b].n; off += 64, k++) {
                if (!(g_t2A[k] != g_t2B[k] && g_t2A[k] == g_hC[k])) continue;
                nch++;
                for (uint32_t o = off; o < off + 64 && o + 4 <= g_dblk[b].n && g_t2NCand < maxc; o += 4)
                    g_t2Cand[g_t2NCand++] = (uintptr_t)g_dblk[b].p + o;
            }
        }
        logf_("TRACE2: %u chunks toggle per render (start1==start3!=start2), %u dwords", nch, g_t2NCand);
        g_t2 = g_t2NCand ? 3 : 0;
        if (!g_t2NCand) t2_cleanup();
        return;
    }
    if (g_t2 == 4 && slot == 1) {
        g_qb = g_qe = 0;
        for (uint32_t i = 0; i < g_t2NCand; i++) g_t2V2[i] = readable(g_t2Cand[i], 4) ? *(uint32_t*)g_t2Cand[i] : 0xDEADDEAD;
        uintptr_t pick[4]; int np = 0, lines = 0;
        for (uint32_t i = 0; i < g_t2NCand; i++) {
            if (g_t2V1[i] == g_t2V2[i]) continue;
            DBlk* bk = blk_of(g_t2Cand[i]);
            float f1, f2; memcpy(&f1, &g_t2V1[i], 4); memcpy(&f2, &g_t2V2[i], 4);
            if (lines++ < 300)
                logf_("TRACE2: %08X (block %08X+%05X size %u): start1=%08X start2=%08X (int %d/%d float %g/%g)",
                      (unsigned)g_t2Cand[i], bk ? (unsigned)(uintptr_t)bk->p : 0, bk ? (unsigned)(g_t2Cand[i] - (uintptr_t)bk->p) : 0, bk ? bk->n : 0,
                      g_t2V1[i], g_t2V2[i], (int)g_t2V1[i], (int)g_t2V2[i], f1, f2);
            if (np < 4 && small_int(g_t2V1[i]) && small_int(g_t2V2[i])) pick[np++] = g_t2Cand[i];
        }
        for (uint32_t i = 0; i < g_t2NCand && np < 4; i++)
            if (g_t2V1[i] != g_t2V2[i]) { int dup = 0; for (int j = 0; j < np; j++) dup |= pick[j] == g_t2Cand[i]; if (!dup) pick[np++] = g_t2Cand[i]; }
        g_watchN = np; memcpy(g_watchAddr, pick, sizeof(uintptr_t) * np);
        for (int i = 0; i < np; i++) logf_("TRACE2: watch[%d] = %08X", i, (unsigned)pick[i]);
        g_t2 = np ? 5 : 0;
        if (!np) { logf_("TRACE2: values did not toggle on the second sample"); t2_cleanup(); }
        return;
    }
}

static void t2_render_end(int slot)
{
    if (g_t2 != 6 || !g_t2Watch) return;
    uintptr_t none[4] = { 0 }; set_watch(0, none);
    if (slot >= 2 || g_tick != g_t2Tick) {
        logf_("TRACE2: writers (EIP = instruction after the write):");
        for (int i = 0; i < g_nHits; i++)
            logf_("TRACE2:   watch[%u] %08X EIP=%08X hits=%u lastVal=%08X", g_hits[i].idx, (unsigned)g_watchAddr[g_hits[i].idx], g_hits[i].eip, g_hits[i].count, g_hits[i].lastVal);
        if (!g_nHits) logf_("TRACE2:   (no writes on the main thread)");
        logf_("TRACE2: done");
        t2_cleanup();
    } else set_watch(g_watchN, g_watchAddr);   /* keep watching the next render of this tick */
}

/* ================================================================ text queue replay
 * The menu/HUD text drawer (callback 0x44CAC0) keeps a std::deque<std::wstring> of
 * strings queued by the game logic and consumes them while drawing (draw, then
 * clear the string and pop it). Extra renders of a tick get the queue back.
 */
typedef struct { uint32_t len; wchar_t* txt; } TqStr;
typedef struct { uint8_t* obj; uint32_t map, mapsize, off, size; int n; TqStr s[32]; int valid; } TqSnap;
static uint8_t* g_tqObjs[8]; static int g_ntq;
static TqSnap g_tq[8];
__attribute__((used)) void* g_tqTramp;
typedef void* (__cdecl *PFN_opnew)(size_t);
static PFN_opnew g_opnew;
static uint32_t g_tqRestored;

static uint32_t g_tqTick[8];
static void tq_snapshot_one(int i);
static void tq_restore_one(int i);
/* Called at the entry of the text drawer (0x44CAC0) with its object: the object is
   alive here, so this is the only place where it is touched. */
static void tq_free_snap(TqSnap* t);
__attribute__((used)) void __cdecl tq_seen(uint8_t* obj)
{
    if (!obj || !g_opnew || !cfg.schedFix || GetCurrentThreadId() != g_mainThread || !g_inRender) return;
    int i;
    for (i = 0; i < g_ntq; i++) if (g_tqObjs[i] == obj) break;
    if (i == g_ntq) {
        if (g_ntq < 8) g_ntq++;
        else { i = (int)(g_tick % 8); }                 /* recycle a slot */
        g_tqObjs[i] = obj; g_tqTick[i] = 0; tq_free_snap(&g_tq[i]); g_tq[i].valid = 0;
    }
    if (g_tqTick[i] != g_tick) { g_tqTick[i] = g_tick; tq_snapshot_one(i); }   /* first draw of this tick */
    else tq_restore_one(i);                                                     /* extra render, same tick */
}
void tq_stub(void);
__asm__(
    ".intel_syntax noprefix\n"
    ".globl _tq_stub\n_tq_stub:\n pushad\n push ecx\n call _tq_seen\n add esp, 4\n popad\n jmp dword ptr [_g_tqTramp]\n"
    ".att_syntax prefix\n");


/* Shadow light objects (fcn 0x452A60, thiscall): each call advances a ring index
 * [obj+0x1844] mod [obj+0x1840] and rewrites the current/previous slot pointers
 * (+0x1848..+0x1854). The original game calls it once per 60Hz frame; with several
 * renders per tick the ring advanced per render, so the shadow pass read a stale
 * slot on some renders (road shadow flicker). Replay those 5 dwords per tick. */
#define SH_MAX 16
static uint8_t* g_shObj[SH_MAX]; static uint32_t g_shTick[SH_MAX], g_shVal[SH_MAX][5];
static int g_nsh; static uint32_t g_shRestored;
void* g_shTramp;
__attribute__((used)) void __cdecl sh_seen(uint8_t* obj)
{
    if (!obj || !cfg.schedFix || GetCurrentThreadId() != g_mainThread || !g_inRender) return;
    int i;
    for (i = 0; i < g_nsh; i++) if (g_shObj[i] == obj) break;
    if (i == g_nsh) { if (g_nsh < SH_MAX) g_nsh++; else i = (int)(g_tick % SH_MAX); g_shObj[i] = obj; g_shTick[i] = 0; }
    uint32_t* p = (uint32_t*)(obj + 0x1844);
    if (g_shTick[i] != g_tick) { g_shTick[i] = g_tick; for (int k = 0; k < 5; k++) g_shVal[i][k] = p[k]; }
    else { for (int k = 0; k < 5; k++) p[k] = g_shVal[i][k]; g_shRestored++; }
}
void sh_stub(void);
__asm__(
    ".intel_syntax noprefix\n"
    ".globl _sh_stub\n_sh_stub:\n pushad\n push ecx\n call _sh_seen\n add esp, 4\n popad\n jmp dword ptr [_g_shTramp]\n"
    ".att_syntax prefix\n");

static void tq_install(void)
{
    HMODULE crt = GetModuleHandleA("msvcr100.dll");
    g_opnew = crt ? (PFN_opnew)GetProcAddress(crt, "??2@YAPAXI@Z") : NULL;
    if (!g_opnew) { logf_("TEXTQ: operator new not found - text queue replay disabled"); return; }
    g_tqTramp = make_detour(0x44CAC0, (void*)tq_stub, 10);
}
static void sh_install(void) { g_shTramp = make_detour(0x452A60, (void*)sh_stub, 10); }

static void tq_free_snap(TqSnap* t) { for (int k = 0; k < t->n; k++) { free(t->s[k].txt); t->s[k].txt = NULL; } t->n = 0; t->valid = 0; }

static void tq_snapshot_one(int i)
{
    {
        TqSnap* t = &g_tq[i]; uint8_t* o = g_tqObjs[i];
        tq_free_snap(t);
        t->obj = o;
        t->map = *(uint32_t*)(o + 0x140); t->mapsize = *(uint32_t*)(o + 0x144);
        t->off = *(uint32_t*)(o + 0x148);  t->size = *(uint32_t*)(o + 0x14C);
        if (!t->size || !t->map || !t->mapsize || t->size > 32) return;
        for (uint32_t k = 0; k < t->size; k++) {
            uint8_t* w = *(uint8_t**)(t->map + ((t->off + k) % t->mapsize) * 4);
            if (!w) { tq_free_snap(t); break; }
            uint32_t len = *(uint32_t*)(w + 0x10), cap = *(uint32_t*)(w + 0x14);
            if (len > 1024) { tq_free_snap(t); break; }
            const wchar_t* src = cap >= 8 ? *(wchar_t**)w : (const wchar_t*)w;
            t->s[k].len = len;
            t->s[k].txt = (wchar_t*)malloc((len + 1) * sizeof(wchar_t));
            memcpy(t->s[k].txt, src, len * sizeof(wchar_t)); t->s[k].txt[len] = 0;
            t->n = k + 1;
        }
        t->valid = t->n == (int)t->size;
    }
}

static void tq_restore_one(int i)
{
    do {
        TqSnap* t = &g_tq[i]; uint8_t* o = g_tqObjs[i];
        if (!t->valid || t->obj != o) break;
        if (*(uint32_t*)(o + 0x140) != t->map || *(uint32_t*)(o + 0x144) != t->mapsize) break;
        if (*(uint32_t*)(o + 0x14C) != 0) break;              /* not consumed: leave alone */
        for (int k = 0; k < t->n; k++) {
            uint8_t* w = *(uint8_t**)(t->map + ((t->off + k) % t->mapsize) * 4);
            if (!w || *(uint32_t*)(w + 0x14) != 7) { t->valid = 0; break; }   /* expect cleared string */
            uint32_t len = t->s[k].len;
            if (len <= 7) {
                memcpy(w, t->s[k].txt, (len + 1) * sizeof(wchar_t));
            } else {
                wchar_t* p = (wchar_t*)g_opnew((len + 1) * sizeof(wchar_t));
                if (!p) { t->valid = 0; break; }
                memcpy(p, t->s[k].txt, (len + 1) * sizeof(wchar_t));
                *(wchar_t**)w = p; *(uint32_t*)(w + 0x14) = len;
            }
            *(uint32_t*)(w + 0x10) = len;
        }
        if (!t->valid) break;
        *(uint32_t*)(o + 0x148) = t->off; *(uint32_t*)(o + 0x14C) = t->size;
        g_tqRestored++;
    } while (0);
}

/* ================================================================ call probes (with F6 capture)
 * Logs, for each captured render, which game functions were called from where.
 */
#define PRB_QUAD   0   /* 0x435070 draw 2D quad     */
#define PRB_SPRITE 1   /* 0x44E5F0 sprite submit    */
#define PRB_QUEUE  2   /* 0x4358E0 2D request queue */
#define PRB_FONT   3   /* 0x44A9C0 clSpriteFont draw   */
static const uintptr_t kProbeVA[4] = { 0x435070, 0x44E5F0, 0x4358E0, 0x44A9C0 };
__attribute__((used)) void* g_prbTramp[4];
typedef struct { uint32_t obj, ret, cnt, f8, len, vec, idx, tbl; } FontHit;
static FontHit g_fontHits[48]; static int g_nFont;
static int g_prbOn;
typedef struct { uint32_t ret; uint32_t cnt; } PrbSite;
static PrbSite g_prbSites[3][32]; static int g_prbNs[3]; static int g_prbQueueSize = -1;

__attribute__((used)) void __cdecl probe_hit(int id, const uint32_t* regs)
{
    if (!g_prbOn || GetCurrentThreadId() != g_mainThread) return;
    uint32_t ret = regs[8];                 /* return address above PUSHAD frame */
    if (id == PRB_FONT) {
        uint32_t o = regs[6];
        for (int i = 0; i < g_nFont; i++) if (g_fontHits[i].obj == o) { g_fontHits[i].cnt++; return; }
        if (g_nFont < 48 && o) {
            const uint8_t* p = (const uint8_t*)o; FontHit* h = &g_fontHits[g_nFont++];
            h->obj = o; h->ret = ret; h->cnt = 1;
            h->f8 = *(uint32_t*)(p + 8); h->len = *(uint32_t*)(p + 0x1C);
            h->vec = (*(uint32_t*)(p + 0x2C) - *(uint32_t*)(p + 0x28)) >> 2;
            h->idx = *(uint32_t*)(p + 0x38);
            h->tbl = (h->idx < 64) ? *(uint32_t*)(0xA44878 + h->idx * 4) : 0xEEEEEEEE;
        }
        return;
    }
    if (id == PRB_QUEUE && g_prbQueueSize < 0) { uint8_t* q = (uint8_t*)regs[6]; g_prbQueueSize = q ? *(int*)(q + 0x4E4C) : -2; }
    PrbSite* t = g_prbSites[id];
    for (int i = 0; i < g_prbNs[id]; i++) if (t[i].ret == ret) { t[i].cnt++; return; }
    if (g_prbNs[id] < 32) { t[g_prbNs[id]].ret = ret; t[g_prbNs[id]].cnt = 1; g_prbNs[id]++; }
}
void probe_stub0(void); void probe_stub1(void); void probe_stub2(void); void probe_stub3(void);
__asm__(
    ".intel_syntax noprefix\n"
    ".globl _probe_stub0\n_probe_stub0:\n pushad\n push esp\n push 0\n call _probe_hit\n add esp, 8\n popad\n jmp dword ptr [_g_prbTramp]\n"
    ".globl _probe_stub1\n_probe_stub1:\n pushad\n push esp\n push 1\n call _probe_hit\n add esp, 8\n popad\n jmp dword ptr [_g_prbTramp+4]\n"
    ".globl _probe_stub2\n_probe_stub2:\n pushad\n push esp\n push 2\n call _probe_hit\n add esp, 8\n popad\n jmp dword ptr [_g_prbTramp+8]\n"
    ".globl _probe_stub3\n_probe_stub3:\n pushad\n push esp\n push 3\n call _probe_hit\n add esp, 8\n popad\n jmp dword ptr [_g_prbTramp+12]\n"
    ".att_syntax prefix\n");

static void probe_install(void)
{
    void* stubs[4] = { (void*)probe_stub0, (void*)probe_stub1, (void*)probe_stub2, (void*)probe_stub3 };
    for (int i = 0; i < 4; i++) g_prbTramp[i] = make_detour(kProbeVA[i], stubs[i], 6);
}

static uint32_t rd_replay(uintptr_t g, int32_t off0, uint32_t off)
{
    uintptr_t b = *(uintptr_t*)g;
    if (b && off0 >= 0) b = *(uintptr_t*)(b + off0);
    return b ? *(uint32_t*)(b + off) : 0xFFFFFFFFu;
}

static char g_prbStart[160];
static void probe_render_begin(int slot)
{
    if (!g_prbOn) return;
    memset(g_prbNs, 0, sizeof g_prbNs); g_prbQueueSize = -1; g_nFont = 0;
    snprintf(g_prbStart, sizeof g_prbStart, "cnt=%u pp=%u refl=%u q(pos=%u n=%u)",
             rd_replay(VA_G_DRAWMGR, -1, 0x3A0), rd_replay(0xA4474C, -1, 0x28), rd_replay(0xA4475C, 0, 0x2EC),
             rd_replay(0xA44730, -1, 0x4E48), rd_replay(0xA44730, -1, 0x4E4C));
    (void)slot;
}

static void probe_render_end(int idx, uint32_t tick, int slot)
{
    if (!g_prbOn) return;
    char b[900]; int n = 0;
    n += snprintf(b + n, sizeof b - n, "PROBE cap%02d tick%u render%d | start %s | end cnt=%u pp=%u refl=%u q(pos=%u n=%u) | queueAtDraw=%d",
                  idx, tick, slot + 1, g_prbStart,
                  rd_replay(VA_G_DRAWMGR, -1, 0x3A0), rd_replay(0xA4474C, -1, 0x28), rd_replay(0xA4475C, 0, 0x2EC),
                  rd_replay(0xA44730, -1, 0x4E48), rd_replay(0xA44730, -1, 0x4E4C), g_prbQueueSize);
    static const char* nm[3] = { "quad", "sprite", "queue" };
    for (int id = 0; id < 3; id++) {
        n += snprintf(b + n, sizeof b - n, " | %s:", nm[id]);
        for (int i = 0; i < g_prbNs[id] && n < (int)sizeof b - 24; i++)
            n += snprintf(b + n, sizeof b - n, " %08X*%u", g_prbSites[id][i].ret, g_prbSites[id][i].cnt);
    }
    logf_("%s", b);
    for (int i = 0; i < g_nFont; i++) {
        FontHit* h = &g_fontHits[i];
        logf_("PROBE   font obj=%08X from=%08X calls=%u  [+8]=%u len=%u glyphs=%u fontIdx=%u table=%08X",
              h->obj, h->ret, h->cnt, h->f8, h->len, h->vec, h->idx, h->tbl);
    }
}

/* ================================================================ frame capture
 * F6: copies the back buffer of N consecutive renders into staging textures on the
 * GPU (cheap, keeps the frame timing intact), then writes them as PNG files into
 * the FBLR_capture folder. Camera/object interpolation is suppressed meanwhile, so
 * renders of the same logic tick should be pixel-identical.
 */
#define CAP_MAX 40
static int g_capArmed, g_capN, g_capWant = 30, g_capStarted;
static ID3D10Texture2D* g_capStg[CAP_MAX];
static uint32_t g_capTickOf[CAP_MAX]; static int g_capSlotOf[CAP_MAX];
static ID3D10Texture2D* g_capResolved;
static D3D10_TEXTURE2D_DESC g_capDesc;
static int g_capRenderInTick;

static ID3D10Texture2D* cap_get_rt(ID3D10Device* dev)
{
    ID3D10RenderTargetView* rtv = NULL; ID3D10DepthStencilView* dsv = NULL;
    dev->lpVtbl->OMGetRenderTargets(dev, 1, &rtv, &dsv);
    if (dsv) dsv->lpVtbl->Release(dsv);
    if (!rtv) return NULL;
    ID3D10Resource* res = NULL; rtv->lpVtbl->GetResource(rtv, &res); rtv->lpVtbl->Release(rtv);
    if (!res) return NULL;
    ID3D10Texture2D* tex = NULL;
    static const GUID IID_Tex2D = { 0x9b7e4c04, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } };
    res->lpVtbl->QueryInterface(res, &IID_Tex2D, (void**)&tex);
    res->lpVtbl->Release(res);
    return tex;
}

static void cap_release_all(void)
{
    for (int i = 0; i < CAP_MAX; i++) if (g_capStg[i]) { g_capStg[i]->lpVtbl->Release(g_capStg[i]); g_capStg[i] = NULL; }
    if (g_capResolved) { g_capResolved->lpVtbl->Release(g_capResolved); g_capResolved = NULL; }
}

static void cap_write_all(void)
{
    char dir[MAX_PATH]; snprintf(dir, sizeof dir, "%sFBLR_capture", g_dir);
    CreateDirectoryA(dir, NULL);
    int bgra = g_capDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM || g_capDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    UINT w = g_capDesc.Width, h = g_capDesc.Height;
    uint8_t* rgb = (uint8_t*)malloc((size_t)w * h * 3);
    if (!rgb) { logf_("CAPTURE: out of memory while writing"); return; }
    stbi_write_png_compression_level = 2;
    for (int i = 0; i < g_capN; i++) {
        ID3D10Texture2D* t = g_capStg[i]; if (!t) continue;
        D3D10_MAPPED_TEXTURE2D m;
        if (FAILED(t->lpVtbl->Map(t, 0, D3D10_MAP_READ, 0, &m))) { logf_("CAPTURE: map failed (%d)", i); continue; }
        for (UINT y = 0; y < h; y++) {
            const uint8_t* src = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
            uint8_t* dst = rgb + (size_t)y * w * 3;
            for (UINT x = 0; x < w; x++) {
                dst[x*3+0] = src[x*4 + (bgra ? 2 : 0)];
                dst[x*3+1] = src[x*4 + 1];
                dst[x*3+2] = src[x*4 + (bgra ? 0 : 2)];
            }
        }
        t->lpVtbl->Unmap(t, 0);
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s\\cap%02d_tick%u_render%d.png", dir, i, g_capTickOf[i], g_capSlotOf[i] + 1);
        if (!stbi_write_png(p, (int)w, (int)h, 3, rgb, (int)w * 3)) logf_("CAPTURE: cannot write %s", p);
    }
    free(rgb);
    logf_("CAPTURE: %d frames written to %s (%ux%u fmt %d msaa %u)", g_capN, dir, w, h, g_capDesc.Format, g_capDesc.SampleDesc.Count);
}

static void cap_pre_render(int firstOfTick)
{
    if (firstOfTick) g_capRenderInTick = 0; else g_capRenderInTick++;
    if (g_capArmed && !g_capStarted && firstOfTick) g_capStarted = 1;   /* start aligned to a tick */
    g_prbOn = g_capArmed && g_capStarted;
}

static void cap_post_render(ID3D10Device* dev)
{
    if (!g_capArmed || !g_capStarted) return;
    ID3D10Texture2D* rt = cap_get_rt(dev);
    if (!rt) { logf_("CAPTURE: no render target bound"); g_capArmed = 0; return; }
    D3D10_TEXTURE2D_DESC d; rt->lpVtbl->GetDesc(rt, &d);
    int ok = d.Format == DXGI_FORMAT_B8G8R8A8_UNORM || d.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB ||
             d.Format == DXGI_FORMAT_R8G8B8A8_UNORM || d.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    if (!ok) { logf_("CAPTURE: unsupported format %d", d.Format); rt->lpVtbl->Release(rt); g_capArmed = 0; return; }
    if (g_capN == 0) g_capDesc = d;
    ID3D10Texture2D* src = rt;
    if (d.SampleDesc.Count > 1) {
        if (!g_capResolved) {
            D3D10_TEXTURE2D_DESC rd = d; rd.SampleDesc.Count = 1; rd.SampleDesc.Quality = 0;
            rd.BindFlags = 0; rd.MiscFlags = 0; rd.Usage = D3D10_USAGE_DEFAULT; rd.CPUAccessFlags = 0; rd.MipLevels = 1; rd.ArraySize = 1;
            dev->lpVtbl->CreateTexture2D(dev, &rd, NULL, &g_capResolved);
        }
        if (g_capResolved) { dev->lpVtbl->ResolveSubresource(dev, (ID3D10Resource*)g_capResolved, 0, (ID3D10Resource*)rt, 0, d.Format); src = g_capResolved; }
    }
    D3D10_TEXTURE2D_DESC sd = d; sd.SampleDesc.Count = 1; sd.SampleDesc.Quality = 0; sd.BindFlags = 0; sd.MiscFlags = 0;
    sd.Usage = D3D10_USAGE_STAGING; sd.CPUAccessFlags = D3D10_CPU_ACCESS_READ; sd.MipLevels = 1; sd.ArraySize = 1;
    int i = g_capN;
    if (!g_capStg[i] && FAILED(dev->lpVtbl->CreateTexture2D(dev, &sd, NULL, &g_capStg[i]))) {
        logf_("CAPTURE: out of video memory after %d frames", i);
        g_capWant = i;
    } else {
        dev->lpVtbl->CopySubresourceRegion(dev, (ID3D10Resource*)g_capStg[i], 0, 0, 0, 0, (ID3D10Resource*)src, 0, NULL);
        g_capTickOf[i] = g_tick; g_capSlotOf[i] = g_capRenderInTick;
        probe_render_end(i, g_tick, g_capRenderInTick);
        g_capN++;
    }
    rt->lpVtbl->Release(rt);
    if (g_capN >= g_capWant) {
        g_prbOn = 0;
        cap_write_all();
        cap_release_all();
        g_capArmed = 0;
    }
}

/* ---------------------------------------------------------------- callbacks */
static void poll_keys(void)
{
    static int prevT, prevS;
    int t = (GetAsyncKeyState(cfg.toggleKey) & 0x8000) != 0;
    int s = (GetAsyncKeyState(cfg.statsKey) & 0x8000) != 0;
    if (t && !prevT) { g_interpOn = !g_interpOn; logf_("Interpolation %s (hotkey)", g_interpOn ? "ON" : "OFF"); }
    static int prevD, prevY;
    int dk = (GetAsyncKeyState(cfg.deltaKey) & 0x8000) != 0;
    int yk = (GetAsyncKeyState(cfg.syncKey) & 0x8000) != 0;
    if (dk && !prevD) { g_renderDeltaOn = !g_renderDeltaOn; logf_("RenderDelta %s (hotkey)", g_renderDeltaOn ? "ON" : "OFF"); }
    if (yk && !prevY) { g_oneRenderPerTick = !g_oneRenderPerTick; logf_("One render per logic tick %s (hotkey)", g_oneRenderPerTick ? "ON" : "OFF"); }
    prevD = dk; prevY = yk;
    static int prevG;
    int gk = (GetAsyncKeyState(cfg.diagKey) & 0x8000) != 0;
    if (gk && !prevG) t2_start();
    prevG = gk;
    static int prevW;
    int wk = (GetAsyncKeyState(cfg.drawKey) & 0x8000) != 0;
    if (wk && !prevW && !g_capArmed) {
        g_capArmed = 1; g_capStarted = 0; g_capN = 0;
        g_capWant = cfg.capFrames < 1 ? 1 : cfg.capFrames > CAP_MAX ? CAP_MAX : cfg.capFrames;
        logf_("CAPTURE: armed (%d frames)", g_capWant);
    }
    if (0) {
        g_ddSeqN = 0;
        memset(g_ddSum, 0, sizeof g_ddSum); g_ddTot[0] = g_ddTot[1] = 0; g_ddRaw[0] = g_ddRaw[1] = g_ddNoSite[0] = g_ddNoSite[1] = 0; g_ddFirstForeign = 0; g_ddPairs = 0; g_ddSlot = -1; g_ddArmed = 1;
        logf_("DRAWDIFF: started");
    }
    prevW = wk;
    if (s && !prevS) {
        logf_("STATS manual: entries=%u camSpeed=%.4f jumpLimit=%.4f maxCamStep=%.4f alpha=%.3f",
              g_tblCount, g_camSpeed, g_jumpLimit, st.maxCamStep, g_alpha);
    }
    prevT = t; prevS = s;
}

static void periodic_stats(LONGLONG now)
{
    static LONGLONG last;
    if (!last) { last = now; return; }
    double el = (now - last) / g_freq;
    if (el < 5.0) return;
    logf_("hooks: inRenderMain=%u/s otherThread=%u/s outsideRender=%u/s rejStack=%u/s rejCamera=%u/s | renderDelta=%s oneRenderPerTick=%s",
          (unsigned)(st.hkMainRender / el), (unsigned)(st.hkOtherThread / el), (unsigned)(st.hkOutside / el),
          (unsigned)(st.rejStack / el), (unsigned)(st.rejCam / el), g_renderDeltaOn ? "on" : "off", g_oneRenderPerTick ? "on" : "off");
    logf_("fx: effects=%d vars=%d restored=%u/s | textq objs=%d restored=%u/s | shadow objs=%d restored=%u/s", g_nfx, g_nfv, (unsigned)(g_fxRestored / el), g_ntq, (unsigned)(g_tqRestored / el), g_nsh, (unsigned)(g_shRestored / el)); g_fxRestored = 0; g_tqRestored = 0; g_shRestored = 0;
    logf_("fps=%.1f logic=%.1f/s interp=%s objInterp=%u/s pass=%u/s volatile=%u/s rejJump=%u rejRot=%u camInterp=%u camCut=%u entries=%u clears=%u camSpeed=%.4f maxCamStep=%.4f jumpLimit=%.4f",
          st.renders / el, st.ticks / el, (g_interpOn && cfg.interp) ? "on" : "off",
          (unsigned)(st.interpObj / el), (unsigned)(st.passObj / el), (unsigned)(st.volObj / el),
          st.rejectJump, st.rejectRot, st.camInterp, st.camCut, g_tblCount, st.clears,
          g_camSpeed, st.maxCamStep, g_jumpLimit);
    uint32_t clears = st.clears;
    memset(&st, 0, sizeof st); st.clears = clears;
    last = now;
}

static void __stdcall hkFrameMove(double fTime, float fElapsed, void* ctx)
{
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    if (!g_mainThread) g_mainThread = GetCurrentThreadId();
    double dt = g_lastQpc ? (q.QuadPart - g_lastQpc) / g_freq : g_step;
    g_lastQpc = q.QuadPart;
    if (!g_logicTime) g_logicTime = fTime;
    poll_keys();

    if (!cfg.enable) { oFrameMove(fTime, fElapsed, ctx); g_tick++; return; }

    if (g_oneRenderPerTick && g_acc + dt < g_step) {   /* diagnostic: block until the next tick is due */
        for (;;) {
            LARGE_INTEGER q2; QueryPerformanceCounter(&q2);
            double dt2 = (q2.QuadPart - g_lastQpc) / g_freq;
            if (g_acc + dt + dt2 >= g_step) { dt += dt2; g_lastQpc = q2.QuadPart; break; }
            if (g_step - (g_acc + dt + dt2) > 0.002) Sleep(1);
        }
    }
    if (g_t2 == 2) { g_alpha = 0; return; }   /* tracer: hold the logic until the 3 renders are hashed */
    if (dt > 0.25) dt = 0.25;           /* long stall (loading, window drag) */
    if (dt < 0) dt = 0;
    g_acc += dt;
    int n = 0;
    while (g_acc >= g_step && n < cfg.maxCatchUp) {
        g_acc -= g_step;
        g_logicTime += g_step;
        oFrameMove(g_logicTime, (float)g_step, ctx);
        g_tick++;
        cam_snapshot();
        n++; st.ticks++;
    }
    if (g_acc >= g_step) g_acc = fmod(g_acc, g_step);   /* drop time we could not catch up */
    g_alpha = g_acc / g_step;
}

static void __stdcall hkFrameRender(void* dev, double fTime, float fElapsed, void* ctx)
{
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    double rdt = g_lastRenderQpc ? (q.QuadPart - g_lastRenderQpc) / g_freq : g_step;
    g_lastRenderQpc = q.QuadPart;
    st.renders++;
    periodic_stats(q.QuadPart);

    if (!cfg.enable) { oFrameRender(dev, fTime, fElapsed, ctx); return; }

    NT_TIB* tib = (NT_TIB*)NtCurrentTeb();
    g_stackLo = (uintptr_t)tib->StackLimit; g_stackHi = (uintptr_t)tib->StackBase;

    /* frame delta seen by render-time code */
    float* mgr = *(float**)VA_G_FPSMGR;
    float savedDelta = 0;
    if (mgr && cfg.renderDelta && g_renderDeltaOn) {
        savedDelta = mgr[0];
        double f = rdt * cfg.logicHz; if (f > 4) f = 4; if (f < 0) f = 0;
        g_renderDeltaFrames = f;
        mgr[0] = (float)f;
    }

    float camSaved[CAMERA_HDR_FLOATS];
    void* cam = *(void**)VA_G_CAMERA;
    int camSwapped = 0;
    int interpNow = g_interpOn && cfg.interp && !g_diag && !g_capArmed && !g_t2;
    if (interpNow && cfg.interpCamera) {
        camSwapped = cam_apply_interp(camSaved);
        /* The opaque 3D pass (0x41D40E) runs BEFORE the render callback rebuilds the
           main camera matrices (0x41D445). Rebuild them now so every pass of this
           frame uses the same (interpolated) camera. */
        if (camSwapped) oCamUpdate(cam);
    }
    if (g_diag) diag_pre_render();

    /* Render-frame scheduling (shadow cascades, reflection every 2nd frame, 2D work)
       is driven by the DrawManager's frame counter, advanced once per render call.
       Keep it advancing once per logic tick: for extra renders in the same tick,
       step it back so the engine recomputes the same schedule. */
    dd_pre_render(dev);
    fx_pre_render(g_tick != g_lastRenderTick);
    cap_pre_render(g_tick != g_lastRenderTick);
    if (cfg.schedFix) {
        /* Render-side state that the engine advances once per render call and that
           assumes one render per game frame. Extra renders inside the same logic
           tick start from exactly the state the first render of that tick saw. */
        /* gptr -> [deref at off0 if off0 >= 0] -> +off */
        static const struct { uintptr_t gptr; int32_t off0; uint32_t off; } kReplay[] = {
            { VA_G_DRAWMGR, -1, 0x3A0  },   /* render frame counter -> shadow/reflection/2D schedule */
            { 0x00A4474C,   -1, 0x28   },   /* post-process render-target ping-pong index */
            { 0x00A4475C,    0, 0x2EC  },   /* road reflection render-target ping-pong index */
            { 0x00A4475C,    0, 0x2F0  },   /* road reflection: current data block pointer   */
            { 0x00A4475C,    0, 0x2F4  },   /* road reflection: previous data block pointer  */
            { 0x00A44730,   -1, 0x4E48 },   /* 2D draw-request ring queue: read position */
            { 0x00A44730,   -1, 0x4E4C },   /* 2D draw-request ring queue: pending count  */
            { 0x00A44754,   -1, 0x2C8  },   /* glare: history render-target ping-pong      */
            { 0x00A44754,   -1, 0x434  },   /* glare: warm-up frame counter                */
            { 0x00A44754,   -1, 0x438  },   /* glare: history reset request (consumed)     */
            { 0x00A44750,   -1, 0x520  },   /* post object: ping-pong index                */
        };
        static uintptr_t base0[16]; static uint32_t val0[16];
        const int n = (int)(sizeof kReplay / sizeof kReplay[0]);
        for (int i = 0; i < n; i++) {
            uintptr_t b = *(uintptr_t*)kReplay[i].gptr;
            if (b && kReplay[i].off0 >= 0) b = *(uintptr_t*)(b + kReplay[i].off0);
            if (g_tick != g_lastRenderTick) { base0[i] = b; if (b) val0[i] = *(uint32_t*)(b + kReplay[i].off); }
            else if (b && b == base0[i]) *(uint32_t*)(b + kReplay[i].off) = val0[i];
        }
    }
    g_lastRenderTick = g_tick;
    probe_render_begin(0);              /* values after the replay restore */
    t2_render_begin(g_capRenderInTick);
    int savedInterp = g_interpOn; if (g_diag || g_capArmed || g_t2) g_interpOn = 0;
    g_inRender = 1;
    oFrameRender(dev, fTime, fElapsed, ctx);
    g_inRender = 0;
    g_interpOn = savedInterp;
    if (g_diag) diag_post_render();
    dd_post_render();
    cap_post_render((ID3D10Device*)dev);
    t2_render_end(g_capRenderInTick);

    if (camSwapped && cam) {
        memcpy(cam, camSaved, sizeof camSaved);
        oCamUpdate(cam);                 /* rebuild matrices from the real (logic) camera */
    }
    if (mgr && cfg.renderDelta && g_renderDeltaOn) mgr[0] = savedDelta;

    if (cfg.maxFps > 0) {                /* simple limiter */
        double target = 1.0 / cfg.maxFps;
        for (;;) {
            LARGE_INTEGER n2; QueryPerformanceCounter(&n2);
            double el = (n2.QuadPart - g_lastRenderQpc) / g_freq;
            if (el >= target) break;
            if (target - el > 0.002) Sleep(1);
        }
    }
}

/* ---------------------------------------------------------------- install */
static int desktop_refresh(void)
{
    DEVMODEA dm; memset(&dm, 0, sizeof dm); dm.dmSize = sizeof dm;
    if (EnumDisplaySettingsA(NULL, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
        return (int)dm.dmDisplayFrequency;
    return 0;
}

static void install(void)
{
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_freq = (double)f.QuadPart;
    g_step = 1.0 / cfg.logicHz;

    static const struct { uintptr_t va; const char* hex; const char* what; } checks[] = {
        { VA_PUSH_FRAMEMOVE,   "68 b0 ec 41 00",       "push FrameMove" },
        { VA_PUSH_FRAMERENDER, "68 20 e3 41 00",       "push FrameRender" },
        { VA_FRAMEMOVE,        "55 8b ec 8b 4d 14",    "FrameMove" },
        { VA_FRAMERENDER,      "55 8b ec 8b 4d 18",    "FrameRender" },
        { VA_MTX_COPY,         "55 8b ec 8b 45 0c d9 00", "Matrix copy" },
        { VA_MTX_MUL,          "55 8b ec 83 ec 38 8b 45", "Matrix mul" },
        { VA_CAM_UPDATE,       "55 8b ec 81 ec 84",    "Camera::Update" },
        { 0x452A60, "55 8b ec 53 8b 1d 24 47 a4 00", "Shadow light update" },
        { 0x00465CB4,          "a1 98 15 a4 00",       "FPS manager ref" },
        { 0x004312A9,          "8b 0d 38 47 a4 00",    "camera ref" },
        { 0x0041D316,          "c7 41 18 3c 00 00 00", "fullscreen refresh" },
        { 0x00430EB4,          "8b 86 a0 03 00 00 ba 01 00 00 00", "DrawManager frame counter" },
        { 0x004313EF,          "8b 3d 4c 47 a4 00",    "post-process object ref" },
        { 0x00453BB3,          "39 46 28 5f 0f 94 c0 33 cd 89 46", "post-process ping-pong" },
        { 0x004618E7,          "33 c0 39 86 ec 02 00 00 0f 94 c0 89 86 ec 02 00 00", "reflection ping-pong" },
        { 0x00461C0E,          "8b 0e e8 9b fc ff ff", "reflection object deref" },
        { 0x004618DB,          "8b 86 f0 02 00 00 89 86 f4 02 00 00", "reflection block pointers" },
        { 0x0044CAC0,          "55 8b ec 6a ff 68 7a 07 87 00", "text queue draw" },
        { 0x0044CB45,          "83 bb 4c 01 00 00 00", "text queue count" },
        { 0x004313D0,          "a1 50 47 a4 00",       "post object ref" },
        { 0x004313DE,          "8b 0d 54 47 a4 00",    "glare object ref" },
        { 0x00455E02,          "39 83 c8 02 00 00",    "glare ping-pong" },
        { 0x00455AE3,          "8b 83 34 04 00 00",    "glare warm-up counter" },
        { 0x00455B04,          "83 bb 38 04 00 00 01", "glare reset flag" },
        { 0x00456FA7,          "39 86 20 05 00 00",    "post object ping-pong" },
        { 0x00430440,          "8b 0d 5c 47 a4 00",    "reflection object ref" },
        { 0x004358EB,          "83 bf 4c 4e 00 00 00", "2D request queue count" },
        { 0x00435B84,          "ff 87 48 4e 00 00",    "2D request queue head" },
        { 0x00431995,          "8b 0d 30 47 a4 00",    "2D request queue ref" },
        { 0x0041D3A6,          "85 f6 74 07 8b ce e8 ef 3a 01 00", "render-start call" },
        { VA_FPSMGR_MINCOUNT,  "7f 03 8d 45 08 8b 00", "FPS manager frame count" },
    };
    for (size_t i = 0; i < sizeof checks / sizeof checks[0]; i++) {
        if (!bytes_eq(checks[i].va, checks[i].hex)) {
            logf_("ERROR: unexpected bytes at 0x%08X (%s). Unsupported Main.exe version - mod disabled.",
                  (unsigned)checks[i].va, checks[i].what);
            return;
        }
    }

    g_tbl = (Entry*)VirtualAlloc(NULL, sizeof(Entry) * TBL_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!g_tbl) { logf_("ERROR: out of memory"); return; }

    uintptr_t fm = (uintptr_t)hkFrameMove, fr = (uintptr_t)hkFrameRender;
    write_mem(VA_PUSH_FRAMEMOVE + 1, &fm, 4);
    write_mem(VA_PUSH_FRAMERENDER + 1, &fr, 4);
    oCopy = (CopyFn)make_detour(VA_MTX_COPY, (void*)hkCopy_entry, 6);
    oMul  = (MulFn) make_detour(VA_MTX_MUL,  (void*)hkMul_entry, 6);
    if (!oCopy || !oMul) { logf_("ERROR: detour failed"); return; }

    if (cfg.fpsMgrFix) {   /* our scheduler already runs exactly one engine frame per logic tick:
           stop the FPS manager from adding catch-up frames (frame skip after loads) */
        static const uint8_t nop2[2] = { 0x90, 0x90 };
        logf_("FpsManagerFix applied");
        write_mem(VA_FPSMGR_MINCOUNT, nop2, 2);
    }
    if (cfg.fsRefresh >= 0) {
        int hz = cfg.fsRefresh ? cfg.fsRefresh : desktop_refresh();
        if (hz > 0) {
            uint32_t v = (uint32_t)hz;
            write_mem(VA_FS_REFRESH_IMM, &v, 4);
            logf_("Exclusive fullscreen refresh rate: %d Hz (game default 60)", hz);
        }
    }
    AddVectoredExceptionHandler(1, veh);
    fx_install();
    probe_install();
    tq_install();
    sh_install();
    g_active = 1;
    logf_("RenderScheduleFix=%d FpsManagerFix=%d EffectStateReplay=%d", cfg.schedFix, cfg.fpsMgrFix, cfg.fxReplay);
    logf_("Installed. logic=%d Hz, interpolation=%s (camera=%d objects=%d), maxCatchUp=%d, maxFPS=%d",
          cfg.logicHz, cfg.interp ? "on" : "off", cfg.interpCamera, cfg.interpObjects, cfg.maxCatchUp, cfg.maxFps);
}

/* ---------------------------------------------------------------- dinput8 proxy */
typedef HRESULT (WINAPI *DI8Create)(HINSTANCE, DWORD, REFIID, LPVOID*, void*);
static HMODULE g_real;

static FARPROC real_proc(const char* name)
{
    if (!g_real) {
        char p[MAX_PATH]; GetSystemDirectoryA(p, MAX_PATH);
        strcat(p, "\\dinput8.dll");
        g_real = LoadLibraryA(p);
    }
    return g_real ? GetProcAddress(g_real, name) : NULL;
}

__declspec(dllexport) HRESULT WINAPI DirectInput8Create(HINSTANCE h, DWORD v, REFIID r, LPVOID* o, void* u)
{
    DI8Create f = (DI8Create)real_proc("DirectInput8Create");
    return f ? f(h, v, r, o, u) : E_FAIL;
}
__declspec(dllexport) HRESULT WINAPI DllCanUnloadNow(void)
{ typedef HRESULT (WINAPI *F)(void); F f = (F)real_proc("DllCanUnloadNow"); return f ? f() : S_FALSE; }
__declspec(dllexport) HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID r, LPVOID* o)
{ typedef HRESULT (WINAPI *F)(REFCLSID, REFIID, LPVOID*); F f = (F)real_proc("DllGetClassObject"); return f ? f(c, r, o) : E_FAIL; }
__declspec(dllexport) HRESULT WINAPI DllRegisterServer(void)
{ typedef HRESULT (WINAPI *F)(void); F f = (F)real_proc("DllRegisterServer"); return f ? f() : E_FAIL; }
__declspec(dllexport) HRESULT WINAPI DllUnregisterServer(void)
{ typedef HRESULT (WINAPI *F)(void); F f = (F)real_proc("DllUnregisterServer"); return f ? f() : E_FAIL; }

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID res)
{
    (void)res;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        GetModuleFileNameA(inst, g_dir, MAX_PATH);
        char* s = strrchr(g_dir, '\\'); if (s) s[1] = 0;
        load_config();
        if (cfg.log) {
            char lp[MAX_PATH]; snprintf(lp, sizeof lp, "%sFBLR_HighFPS.log", g_dir);
            g_log = fopen(lp, "w");
        }
        logf_("FBLR High Refresh Rate Mod v0.20 (diagnostic)");
        /* only patch the game executable */
        char exe[MAX_PATH]; GetModuleFileNameA(NULL, exe, MAX_PATH);
        const char* base = strrchr(exe, '\\'); base = base ? base + 1 : exe;
        if (_stricmp(base, "Main.exe") != 0) { logf_("Host is %s, not Main.exe - not patching.", base); return TRUE; }
        if (cfg.enable) install(); else logf_("Disabled in ini.");
    }
    return TRUE;
}
