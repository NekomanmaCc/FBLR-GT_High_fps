/* Native test of the signature resolver (no Windows needed).
 * Build: gcc -O2 -o test_resolve tools/test_resolve.c
 * Run:   ./test_resolve path/to/Main.exe        (prints every location found)
 *        ./test_resolve Main_fake_update.exe     (see tools/sim_update.py)
 * Maps the PE sections like the loader would, then runs the same code as the DLL. */
#include <stdio.h>
#include <stdlib.h>
#include "../src/fblr_resolve.h"
int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s Main.exe\n", argv[0]); return 2; }
    FILE* f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    uint8_t* d = malloc(n); if (fread(d, 1, n, f) != (size_t)n) return 1; fclose(f);
    uint32_t pe = *(uint32_t*)(d + 0x3C);
    uint16_t nsec = *(uint16_t*)(d + pe + 6), optsz = *(uint16_t*)(d + pe + 20);
    uint8_t* opt = d + pe + 24;
    uint32_t base = *(uint32_t*)(opt + 28), sizeImg = *(uint32_t*)(opt + 56);
    uint8_t* img = calloc(1, sizeImg);
    ImageInfo ii = { img, base, 0, 0, base + sizeImg, argc > 2 ? 0 : 1 };
    uint8_t* sh = opt + optsz;
    for (int i = 0; i < nsec; i++, sh += 40) {
        uint32_t va = *(uint32_t*)(sh + 12), raw = *(uint32_t*)(sh + 16), ptr = *(uint32_t*)(sh + 20), ch = *(uint32_t*)(sh + 36);
        memcpy(img + va, d + ptr, raw);
        if (ch & 0x20000000 && !ii.textLo) { ii.textLo = base + va; ii.textHi = base + va + raw; }
    }
    SigResults r; Addrs a;
    resolve_all(&ii, &r); resolve_addrs(&ii, &r, &a);
    for (int i = 0; i < SIG_COUNT; i++)
        printf("%-18s hits=%d at=%08lx known=%08lx\n", kSigs[i].name, r.hits[i], (unsigned long)r.at[i], (unsigned long)kSigs[i].knownVA);
    printf("missing=%d relocated=%d\n", a.missing, a.relocated);
#define P(x) printf("%-16s %08lx\n", #x, (unsigned long)a.x)
    P(pushFrameMove); P(pushFrameRender); P(frameMove); P(frameRender); P(mtxCopy); P(mtxMul); P(camUpdate); P(gCamera); P(gFpsMgr);
    P(gDrawMgr); P(gPostFx); P(gRefl); P(g2DQ); P(gGlare); P(gPostObj);
    printf("ok drawmgr=%d postfx=%d refl=%d 2dq=%d glare=%d postobj=%d\n", a.okDrawMgr, a.okPostFx, a.okRefl, a.ok2DQ, a.okGlare, a.okPostObj);
    P(textqDraw); P(shadowLight); P(fsRefreshImm); P(wndStore); P(gHwnd); P(gDispMode); P(gSettings);
    return 0;
}
