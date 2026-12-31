#include "overrides.h"

/*
 * 0004000000055F00: a step of the game lasts two refreshes, as on the console.
 *
 * The game waits for a refresh only when none came since its last swap: its pace is the console's graphics chip's,
 * 30 steps a second. Here the chip is faster, and it made 30 to 46 uneven steps a second, its time and its pictures
 * spent on steps the console never makes. This waits, before the frame's list is begun (0x00117CDC), until two
 * refreshes have gone by since the last step began; a step that took longer does not wait.
 *
 * The same as the profile of its other region (tools/engine_overrides/0004000000076500.c, lm2_wait_step), whose
 * functions and data at these addresses this region's code has too: 0x00117CDC (nngxBindCmdlist 0x001431B0 and
 * nngxRunCmdlist 0x001086C0 called from it, returning to 0x00117D5C), the refresh wait 0x00108900 and the top screen's
 * refreshes counted at 0x009AB3AC (its base 0x009AB258, + 340). Its game code lies elsewhere: that profile's high
 * frame rate is not for this one.
 */

#define DM_VBLANKS 0x009AB3ACu  /* the top screen's refreshes counted */
#define DM_SENTINEL 0x00117CE0u /* a place inside 0x00117CDC that no call returns to: the end of a call made here */

static uint32_t g_begun; /* the refresh the step began at */

static int dm_call1(Context *ctx, uint32_t entry, uint32_t a0) {
    uint32_t gone = 0;
    ctx->r[0] = a0;
    ctx->r[14] = DM_SENTINEL;
    ctx->thumb = entry & 1u;
    ctx->r[15] = entry & (ctx->thumb ? ~1u : ~3u);
    for (;;) {
        ctx->exit = 0;
        recomp_call(ctx);
        if (ctx->exit == EXIT_BUDGET) {
            ctx->exit = 0;
            ctx->host->svc(ctx, 0xFFu);
            if (ctx->exit) return 0;
            gone = 1;
            continue;
        }
        if (ctx->r[15] == DM_SENTINEL && !ctx->thumb) {
            ctx->exit = 0;
            if (gone) ctx->host->svc(ctx, 0xFEu);
            return 1;
        }
        if (ctx->exit == EXIT_UNWIND && ctx->host->lookup(ctx, ctx->r[15] | ctx->thumb)) {
            gone = 1;
            ctx->host->svc(ctx, 0xFEu);
            continue;
        }
        if (ctx->exit) return 0;
        if (gone) ctx->host->svc(ctx, 0xFEu);
    }
}

RECOMP_OVERRIDE(0x00117CDC) {
    const uint32_t back = ctx->r[14];
    while (mem_read32(ctx, DM_VBLANKS) - g_begun < 2u)
        if (!dm_call1(ctx, 0x00108900u, 0x400u)) return; /* a refresh waited for, as the game's own wait does */
    g_begun = mem_read32(ctx, DM_VBLANKS);
    ctx->r[14] = back;
    CALL(RECOMP_ORIGINAL(0x00117CDC));
}
