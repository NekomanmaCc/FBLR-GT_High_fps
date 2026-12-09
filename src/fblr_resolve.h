/*
 * Address resolver: finds every location the mod depends on by byte signature
 * (fblr_sigs.h), so the mod keeps working if a game update only moves code/data.
 *
 * Portable C (no Windows calls) so the same code runs in a native test harness.
 * The image is accessed through `img`, where the byte at virtual address VA is
 * img[VA - imageBase]. In the DLL img == (uint8_t*)imageBase.
 */
#ifndef FBLR_RESOLVE_H
#define FBLR_RESOLVE_H
#include <stdint.h>
#include <string.h>
#include "fblr_sigs.h"

typedef struct {
    const uint8_t* img; uintptr_t base;        /* image mapping */
    uintptr_t textLo, textHi;                  /* .text [lo, hi) as VAs */
    uintptr_t imgHi;                           /* base + SizeOfImage */
    int sanity;                                /* 1 = check that targets look plausible */
} ImageInfo;

typedef struct {
    uintptr_t at[SIG_COUNT];     /* VA of each signature match, 0 = not found / ambiguous */
    int       hits[SIG_COUNT];   /* number of matches */
} SigResults;

#define SIG_MAXLEN 96
typedef struct { uint8_t b[SIG_MAXLEN]; uint8_t lit[SIG_MAXLEN]; int n; } SigPat;

static int sig_parse(const char* s, SigPat* p)
{
    p->n = 0;
    while (*s && p->n < SIG_MAXLEN) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (s[0] == '?') { p->b[p->n] = 0; p->lit[p->n] = 0; s += 2; }
        else {
            unsigned v = 0;
            for (int k = 0; k < 2; k++) {
                char c = s[k]; v <<= 4;
                v |= (c >= '0' && c <= '9') ? (unsigned)(c - '0') : (c >= 'a' && c <= 'f') ? (unsigned)(c - 'a' + 10) : (unsigned)(c - 'A' + 10);
            }
            p->b[p->n] = (uint8_t)v; p->lit[p->n] = 1; s += 2;
        }
        p->n++;
    }
    return p->n;
}

/* count matches of p in [lo, hi); returns count (stops counting at 2), *first = first match */
static int sig_scan(const ImageInfo* ii, const SigPat* p, uintptr_t* first)
{
    /* anchor on the longest literal run */
    int best = 0, bs = 0, run = 0, rs = 0;
    for (int i = 0; i <= p->n; i++) {
        if (i < p->n && p->lit[i]) { if (!run) rs = i; run++; }
        else { if (run > best) { best = run; bs = rs; } run = 0; }
    }
    if (best == 0) return 0;
    const uint8_t* t = ii->img + (ii->textLo - ii->base);
    size_t len = ii->textHi - ii->textLo;
    int count = 0; *first = 0;
    for (size_t i = (size_t)bs; i + (size_t)(p->n - bs) <= len; ) {
        const uint8_t* q = (const uint8_t*)memchr(t + i, p->b[bs], len - i - (size_t)(p->n - bs) + 1);
        if (!q) break;
        i = (size_t)(q - t);
        if (memcmp(q, p->b + bs, (size_t)best) == 0) {
            const uint8_t* st = q - bs; int ok = 1;
            for (int k = 0; k < p->n; k++) if (p->lit[k] && st[k] != p->b[k]) { ok = 0; break; }
            if (ok) {
                if (!count) *first = ii->textLo + (uintptr_t)(st - t);
                if (++count >= 2) return count;
            }
        }
        i++;
    }
    return count;
}

static void resolve_all(const ImageInfo* ii, SigResults* r)
{
    SigPat p;
    for (int i = 0; i < SIG_COUNT; i++) {
        r->at[i] = 0; r->hits[i] = 0;
        if (!sig_parse(kSigs[i].pat, &p)) continue;
        uintptr_t va;
        r->hits[i] = sig_scan(ii, &p, &va);
        if (r->hits[i] == 1) r->at[i] = va;
    }
}

static uint32_t rd32(const ImageInfo* ii, uintptr_t va) { uint32_t v; memcpy(&v, ii->img + (va - ii->base), 4); return v; }
static int in_text(const ImageInfo* ii, uintptr_t va) { return va >= ii->textLo && va < ii->textHi; }
static int in_data(const ImageInfo* ii, uintptr_t va)   /* inside the image, outside .text, 4-aligned */
{
    return va >= ii->base && va + 4 <= ii->imgHi && !in_text(ii, va) && (va & 3) == 0;
}
/* imm32 at sig match + off, read as a global variable address (0 if missing / implausible) */
static uintptr_t sig_global(const ImageInfo* ii, const SigResults* r, int sig, int off)
{
    if (!r->at[sig]) return 0;
    uintptr_t g = rd32(ii, r->at[sig] + (uintptr_t)off);
    if (ii->sanity && !in_data(ii, g)) return 0;
    return g;
}
/* imm32 at sig match + off, read as a function address that must start with push ebp; mov ebp, esp */
static uintptr_t sig_func(const ImageInfo* ii, const SigResults* r, int sig, int off)
{
    if (!r->at[sig]) return 0;
    uintptr_t f = rd32(ii, r->at[sig] + (uintptr_t)off);
    if (ii->sanity) {
        if (!in_text(ii, f)) return 0;
        const uint8_t* q = ii->img + (f - ii->base);
        if (!(q[0] == 0x55 && q[1] == 0x8B && q[2] == 0xEC)) return 0;
    }
    return f;
}

/* Everything the mod needs, resolved. 0 = unavailable. */
typedef struct {
    /* core */
    uintptr_t pushFrameMove, pushFrameRender, frameMove, frameRender;
    uintptr_t mtxCopy, mtxMul, camUpdate, gCamera, gFpsMgr;
    /* render-state replay */
    uintptr_t gDrawMgr, gPostFx, gRefl, g2DQ, gGlare, gPostObj;
    int okDrawMgr, okPostFx, okRefl, ok2DQ, okGlare, okPostObj;
    /* hooks */
    uintptr_t textqDraw, shadowLight, fsRefreshImm, wndStore, gHwnd, gDispMode, gSettings;
    int relocated;      /* number of signatures found at a different VA than the known build */
    int missing;        /* number of signatures not found (or ambiguous) */
} Addrs;

static void resolve_addrs(const ImageInfo* ii, const SigResults* r, Addrs* a)
{
    memset(a, 0, sizeof *a);
    for (int i = 0; i < SIG_COUNT; i++) {
        if (!r->at[i]) a->missing++;
        else if (r->at[i] != kSigs[i].knownVA) a->relocated++;
    }
#define AT(s) (r->at[SIG_##s])
    a->pushFrameMove   = AT(PUSH_FRAMEMOVE);
    a->pushFrameRender = AT(PUSH_FRAMERENDER);
    a->frameMove       = sig_func(ii, r, SIG_PUSH_FRAMEMOVE, 1);
    a->frameRender     = sig_func(ii, r, SIG_PUSH_FRAMERENDER, 1);
    if (!a->frameMove || !a->frameRender) a->pushFrameMove = a->pushFrameRender = 0;
    a->mtxCopy   = AT(MTX_COPY);
    a->mtxMul    = AT(MTX_MUL);
    a->camUpdate = AT(CAM_UPDATE);
    a->gCamera   = sig_global(ii, r, SIG_REF_CAMERA, 2);
    a->gFpsMgr   = sig_global(ii, r, SIG_REF_FPSMGR, 1);

    a->gDrawMgr  = sig_global(ii, r, SIG_REF_DRAWMGR, 2);
    a->okDrawMgr = a->gDrawMgr && AT(CHK_DRAWMGR_3A0);
    a->gPostFx   = sig_global(ii, r, SIG_REF_POSTFX, 2);
    a->okPostFx  = a->gPostFx && AT(CHK_POSTFX_28);
    a->gRefl     = sig_global(ii, r, SIG_REF_REFL, 2);
    a->okRefl    = a->gRefl && AT(CHK_REFL_2EC) && AT(CHK_REFL_2F0) && AT(CHK_REFL_DEREF);
    a->g2DQ      = sig_global(ii, r, SIG_REF_2DQ, 2);
    a->ok2DQ     = a->g2DQ && AT(CHK_2DQ_4E4C) && AT(CHK_2DQ_4E48);
    a->gGlare    = sig_global(ii, r, SIG_REF_GLARE, 2);
    a->okGlare   = a->gGlare && AT(CHK_GLARE_2C8) && AT(CHK_GLARE_434) && AT(CHK_GLARE_438);
    a->gPostObj  = sig_global(ii, r, SIG_REF_POSTOBJ, 1);
    a->okPostObj = a->gPostObj && AT(CHK_POSTOBJ_520);
    /* cross-check: REF_POSTOBJ also loads the glare object (+16) and the shadow
       update loads the draw manager (+6): both must agree with the main refs */
    if (a->gPostObj && a->gGlare && sig_global(ii, r, SIG_REF_POSTOBJ, 16) != a->gGlare) a->okPostObj = a->okGlare = 0;

    a->textqDraw   = AT(TEXTQ_DRAW) && AT(CHK_TEXTQ_14C) ? AT(TEXTQ_DRAW) : 0;
    a->shadowLight = AT(SHADOW_LIGHT);
    if (a->shadowLight && sig_global(ii, r, SIG_SHADOW_LIGHT, 6) != a->gDrawMgr) a->shadowLight = 0;
    a->fsRefreshImm = AT(FS_REFRESH) ? AT(FS_REFRESH) + 3 : 0;
    a->wndStore  = AT(WND_STORE);
    a->gHwnd     = sig_global(ii, r, SIG_WND_STORE, 2);
    a->gDispMode = sig_global(ii, r, SIG_REF_DISPMODE, 2);
    a->gSettings = sig_global(ii, r, SIG_REF_SETTINGS, 2);
    if (!a->gHwnd || !a->gDispMode || !a->gSettings) a->wndStore = 0;
#undef AT
}
#endif
