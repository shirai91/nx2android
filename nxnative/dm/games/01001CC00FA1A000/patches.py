"""Per-build DIVA Mega Mix US display preset and movie queue fixes."""
import struct


def words(*xs):
    return struct.pack('<' + 'I' * len(xs), *xs).hex()


def branch(pc, target, link=True):
    delta = target - pc
    assert delta % 4 == 0 and -(1 << 27) <= delta < (1 << 27)
    return (0x94000000 if link else 0x14000000) | ((delta >> 2) & 0x3ffffff)


# With fast host decoders, MovieReceiveInput can fill the 128-message queue
# while its sole reader is trying to send another work notification to itself.
# The reader then blocks forever, including during Stop. At these two sites
# only, a pending work/stop notification suffices. Do not change other sends.
# The bundled SDK's MessageQueueType has capacity at +0x28, count at +0x2c.
# Use the 12-byte alignment gap following a RET in this build. Validate the
# RET as well as the padding and both original send sites at rewrite time.
RET = 0xd65f03c0


def display_and_movie(preset, send, check, retry, video, audio):
    # Both engines use the same 28-byte display table. Index 17 selects
    # 2560x1440 without changing the simulation clock or camera aspect.
    result = [
        (preset, words(0xb9402660), words(0x52800220),
         'Start with the engine 2560x1440 preset, leaving timing unchanged'),
        (check - 4, words(RET, 0, 0, 0),
         words(RET, 0xb9402c08, 0x35ffffc8, branch(check + 8, send, False)),
         'Movie input worker: ldr w8,[x0,#44] / cbnz w8,ret / b SendMessageQueue'),
    ]
    # The player normally retries its output work only if the whole list
    # contains <= 7 frames. That list includes pending picture copies. The
    # host's 16 decoder slots plus game textures can keep it above seven
    # while there are free game textures. Retry from the playback clock
    # until a full host queue can be serviced, without flushing either codec.
    result.append((retry, words(0xf1001d1f), words(0xf1007d1f),
                   'Allow movie texture copy retries with up to 31 pending video entries'))
    for pc, kind in [(video, 'video'), (audio, 'audio')]:
        result.append((pc, words(branch(pc, send)), words(branch(pc, check)),
                       'Coalesce redundant ' + kind + ' decoder self-notifications'))
    return result


CUTS = {
    # Table at 0x9c38f4 in v0 and at 0xb14394 in v393216.
    '8cf5d24227c5dd98f144d49a89664241': display_and_movie(
        0x1cd254, 0x8aba60, 0x610344, 0x612764, 0x6101d8, 0x610540),
    '179265bd41f7781dac979e7770201124': display_and_movie(
        0x200a74, 0x9f9ce0, 0x6f9144, 0x6fb564, 0x6f8fd8, 0x6f9340),
}
