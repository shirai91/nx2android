# Astral Chain (01007300020FA000): the rewriter's patches of this game's own builds. dm/tools/patch_nso.py loads every profile's patches.py and applies those of a module's
# NSO build ID; CUTS, OBS and FRAME_STEP as described there ("Registered patches"). Only a render-scale stub: no frame step (the game keeps its own interval logic, state target 0)
from nso_asm import ADRP, B

# Render scale (state +0x10, float written by the loader: DM_RENDER_SCALE, 1.0 by default). The engine has no resolution ratio of its own: it picks its render size once,
# 1600x900 docked or 1280x720 handheld by the flag main+0x9c2e40(0x20000000) reads, and builds its targets at that size (main+0x40dfd0, main+0x40e180 full and half size,
# main+0x40e2e0). Two places pick it: the start (main+0x40d5e0, csel w19 / w20) and the operation-mode change (main+0x40fb00, the same csel pair, then main+0x40e180 and
# main+0x40e2e0 again). The stubs multiply that size by the factor, the width rounded down to a multiple of 64 and the height to a multiple of 36. Every size
# the game picks (1600x900, 1280x720 and the sets below) is a multiple of 32 wide and 9 high: its light-culling compute shader (cae4a5941da3f59e,
# 32x9 threads a group) is dispatched width/32 x height/9 groups, and the lit passes' fragment shaders (46764e5671687c6f and others) walk each tile's
# light list until a 0xffff entry. With height 536 (720 x 0.75 rounded to 8) the dispatch covered 531 rows. The last rows' lists were never written,
# their loop read zeros and never ended, and the GPU hung on the first lit frame after a save loaded (picture frozen, sound on, GPU at 99%).
# 64 and 36 keep the half-size targets on 32 x 18 as well. The getters main+0x4328c0 (1600x900) and main+0x4328e0 (1280x720)
# are left alone: they size the swap chain (main+0x9e869c, window init; main+0x9e91a0, its resize on a mode change), which stays at the output size. The size is fixed when the targets are built: set the factor before the game starts, and do not use DM_DYN_SCALE.
# At both csel sites x8 / w9 are reloaded right after and s0 / s1 hold nothing (a call precedes)
UDIV = lambda d, n, m: 0x1AC00800 | (m << 16) | (n << 5) | d
MUL = lambda d, n, m: 0x1B007C00 | (m << 16) | (n << 5) | d
H36 = lambda r: [0x52800489, UDIV(r, r, 9), MUL(r, r, 9)]   # mov w9,#36; wR = wR / 36 x 36
def _scale(rw, rh, ra):   # ldr s1,[xA,#0x10]; skip unless 0 < factor < 1; wW = (wW x factor) & ~63; wH = (wH x factor) / 36 x 36
    return [0xBD401001 | (ra << 5),
            0x1E2E1000,   # fmov s0,#1.0
            0x1E202020,   # fcmp s1,s0
            0x540001AA,   # b.ge done
            0x1E202028,   # fcmp s1,#0.0
            0x5400016D,   # b.le done
            0x1E220000 | (rw << 5), 0x1E210800, 0x1E390000 | rw, 0x121A6400 | (rw << 5) | rw,
            0x1E220000 | (rh << 5), 0x1E210800, 0x1E390000 | rh] + H36(rh)

def frame_step(ctx):
    here, emit, fs_site, fs_put, FS_STATE_OFF = ctx.here, ctx.emit, ctx.site, ctx.put, ctx.state
    for site in (0x40d5f4, 0x40fb18):   # csel w20,w9,w8,eq (after csel w19)
        fs_site(site, '3401881a')
        start = here(); emit(0x1A880134)   # csel w20,w9,w8,eq (original)
        emit(ADRP(8, here(), FS_STATE_OFF))
        for w in _scale(19, 20, 8): emit(w)
        emit(B(here(), site + 4))
        fs_put(site, [B(site, start)], 'render size (w19 x w20) x the host render scale (1.0 = original)')
    # The three extra target sets (main+0x40f0c0 calls main+0x40fb60 with idx 0, 1, 2) pick docked sizes only when the main target is 1600 wide
    # (cmp w0,#0x640), else the handheld ones, and each must fit the main target (its depth comes from GOT 0xdba790). Scaled, the main target was
    # 1200 wide, so the handheld 1280x720 set was built against a 1200x672 depth, its creation failed and main+0x9d0eb8 crashed on a null texture at
    # start. The stub repeats those three calls with the mode picked against the scaled 1600 and both sizes scaled the same way as the main target.
    BL = lambda frm, to: 0x94000000 | (((to - frm) >> 2) & 0x3FFFFFF)
    MOVW = lambda d, imm: 0x52800000 | (imm << 5) | d
    SCALE = lambda r: [0x1E230002 | (r << 5), 0x1E210842, 0x1E390040 | r]   # ucvtf s2,wR; fmul s2,s2,s1; fcvtzu wR,s2 (then rounded as in _scale)
    fs_site(0x40f17c, 'e00315aa')   # mov x0,x21 (before the first width read)
    start = here()
    emit(ADRP(8, here(), FS_STATE_OFF)); emit(0xBD401101)   # ldr s1,[x8,#0x10]
    emit(0x1E2E1000); emit(0x1E202020)                      # fmov s0,#1.0; fcmp s1,s0
    emit(0x5400006A)                                        # b.ge original (+3)
    emit(0x1E202028)                                        # fcmp s1,#0.0
    emit(0x5400006C)                                        # b.gt scaled (+3)
    emit(0xAA1503E0); emit(B(here(), 0x40f180))             # original: mov x0,x21; back
    for idx, wd, hd, wh, hh in ((0, 1600, 900, 1280, 720), (1, 1440, 810, 1024, 630), (2, 1280, 810, 800, 630)):
        emit(0xAA1503E0); emit(BL(here(), 0x9d22f0))        # mov x0,x21; bl width
        emit(ADRP(8, here(), FS_STATE_OFF)); emit(0xBD401101)
        emit(MOVW(8, 1600)); emit(0x1E230102); emit(0x1E210842); emit(0x1E390048); emit(0x121A6508)   # w8 = scaled 1600 (& ~63)
        emit(0x6B08001F)                                    # cmp w0,w8
        emit(MOVW(8, wd)); emit(MOVW(9, wh)); emit(0x1A890101)   # csel w1,w8,w9,eq
        emit(MOVW(8, hd)); emit(MOVW(9, hh)); emit(0x1A890102)   # csel w2,w8,w9,eq
        for w in SCALE(1) + [0x121A6421] + SCALE(2) + H36(2): emit(w)   # w1 & ~63; w2 / 36 x 36
        emit(MOVW(0, idx)); emit(BL(here(), 0x40fb60))
    emit(MOVW(20, 0x276)); emit(MOVW(22, 0x32a)); emit(B(here(), 0x40f1e8))
    fs_put(0x40f17c, [B(0x40f17c, start)], 'extra target sets sized to match the scaled render size')
    # Those sets are the game's own dynamic resolution (main+0x4183a0 picks one by the index at [GOT 0xdb9ab0]+0xa034): they are rounded the same way
    ctx.render_scale = 1

FRAME_STEP = {'4b159f0f7a360669738390ee8657b4f0': frame_step}
