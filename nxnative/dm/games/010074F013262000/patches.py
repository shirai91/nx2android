# Xenoblade Chronicles 3 (010074F013262000): 60 fps FRAME_STEP stubs for main build 82d187fe9ef9be921b8e1b1cddf7bd28 (updates 2.2.0 and 2.2.1).
# Verified against extracted v655360 ExeFS/main (2026-12-21).
# Every stub checks the live vsync interval at main+0x1b42db0 (written by fpslock.tsv), so all three are harmless no-ops at 30 fps and during cutscenes:
#   1. Dynamic resolution frametime target (main+0x124f518): returns 1/60 s when interval == 1, else calls the original period() method.
#   2. Ether-gathering crash fix (main+0x67360): keeps [x21, #0x214] at 1/30 s (0x3d088889) when x21 != NULL and interval == 1 (FPSLocker etherFix).
#   3. Event-player completion margin (main+0x338b68 & main+0x338d34): halves the 1/30 s end margin to 1/60 s when interval == 1 (upstream seedds/nxnative).
from nso_asm import ADRP, B, BEQ

INTERVAL_OFF = 0x1b42db0


def _ldrw(rt, rn, byte_off):
    assert byte_off % 4 == 0 and 0 <= byte_off < 0x4000
    return 0xb9400000 | ((byte_off // 4) << 10) | (rn << 5) | rt


def _strw(rt, rn, byte_off):
    assert byte_off % 4 == 0 and 0 <= byte_off < 0x4000
    return 0xb9000000 | ((byte_off // 4) << 10) | (rn << 5) | rt


def _cmp_imm(rn, imm12):
    return 0x7100001f | (imm12 << 10) | (rn << 5)


def _bne(frm, to):
    return BEQ(frm, to) | 1


def _movz_w(rd, imm16):
    return 0x52800000 | (imm16 << 5) | rd


def _movk_w_lsl16(rd, imm16):
    return 0x72a00000 | (imm16 << 5) | rd


def _cbz_x(rt, frm, to):
    off = to - frm
    assert -(1 << 20) <= off < (1 << 20) and off % 4 == 0
    return 0xb4000000 | (((off >> 2) & 0x7ffff) << 5) | rt


def frame_step(ctx):
    here, emit, fs_site, fs_put = ctx.here, ctx.emit, ctx.site, ctx.put

    # 1. Dynamic resolution frametime target at main+0x124f518 (ldr x8, [x8, #0xc8]; blr x8)
    fs_site(0x124f518, '086540f900013fd6')
    dr_start = here()
    emit(ADRP(8, here(), INTERVAL_OFF))
    emit(_ldrw(8, 8, INTERVAL_OFF & 0xfff))
    emit(_cmp_imm(8, 1))
    emit(_bne(here(), here() + 20))   # skip movz/movk/fmov/b -> dr_orig
    emit(_movz_w(8, 0x8889))          # 1/60f = 0x3c888889
    emit(_movk_w_lsl16(8, 0x3c88))
    emit(0x1e270100)                  # fmov s0, w8
    emit(B(here(), 0x124f520))
    # dr_orig:
    emit(0xf9400008)                  # ldr x8, [x0]
    emit(0xf9406508)                  # ldr x8, [x8, #0xc8]
    emit(0xa9bf7bfd)                  # stp x29, x30, [sp, #-16]!
    emit(0xd63f0100)                  # blr x8
    emit(0xa8c17bfd)                  # ldp x29, x30, [sp], #16
    emit(B(here(), 0x124f520))
    fs_put(0x124f518, [B(0x124f518, dr_start), 0xd503201f],
           'DR frametime target: 1/60 s when vsync interval == 1, else original period()')

    # 2. Ether-gathering crash fix at main+0x67360 (ldr x21, [x0])
    fs_site(0x67360, '150040f9')
    eth_start = here()
    emit(0xf9400015)                  # ldr x21, [x0]
    emit(_cbz_x(21, here(), here() + 32))   # skip if x21 == NULL -> eth_done
    emit(ADRP(8, here(), INTERVAL_OFF))
    emit(_ldrw(8, 8, INTERVAL_OFF & 0xfff))
    emit(_cmp_imm(8, 1))
    emit(_bne(here(), here() + 16))   # skip if interval != 1 -> eth_done
    emit(_movz_w(8, 0x8889))          # 1/30f = 0x3d088889
    emit(_movk_w_lsl16(8, 0x3d08))
    emit(_strw(8, 21, 0x214))         # str w8, [x21, #0x214]
    # eth_done:
    emit(B(here(), 0x67364))
    fs_put(0x67360, [B(0x67360, eth_start)],
           'ether-gathering >30 fps crash fix: clamp [x21, #0x214] to 1/30 s when interval == 1')

    # 3. Event-player completion margin (both sites: track @ 0x338b68, base @ 0x338d34)
    # Both overwrite s2 right afterwards, and x8 is dead at both sites.
    for site, orig_hex, orig_word, label in (
        (0x338b68, 'a102271e', 0x1e2702a1, 'blocking event tracks'),
        (0x338d34, '0101271e', 0x1e270101, 'event completion base'),
    ):
        fs_site(site, orig_hex)
        st = here()
        emit(orig_word)               # original fmov s1, wR (1/30 s)
        emit(ADRP(8, here(), INTERVAL_OFF))
        emit(_ldrw(8, 8, INTERVAL_OFF & 0xfff))
        emit(_cmp_imm(8, 1))
        emit(_bne(here(), here() + 12))   # skip fmov/fmul if interval != 1
        emit(0x1e2c1002)              # fmov s2, #0.5
        emit(0x1e220821)              # fmul s1, s1, s2
        emit(B(here(), site + 4))
        fs_put(site, [B(site, st)],
               f'event completion margin ({label}): 1/60 s when interval == 1, else 1/30 s')


FRAME_STEP = {'82d187fe9ef9be921b8e1b1cddf7bd28': frame_step}
