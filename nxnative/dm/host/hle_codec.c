// nn::codec::HardwareOpusDecoder: the real device decodes in hardware via the hwopus service (the game's audio and cutscene tracks are all Opus; this is not an online feature).
// Host: the constructor instead constructs the SDK's software OpusDecoder in the same memory (the sdk bundles libopus, native ARM).
// Basis: both are implementations of nn::codec::IOpusDecoder, with the 10 vtable slots identical one by one in order and signature (destructor×2, GetWorkBufferSize, IsInitialized,
// Initialize, Finalize, GetSampleRate, GetChannelCount, Reset, DecodeInterleaved); the game allocates 0x40 bytes and the software object is 0x30 bytes.
#include "hle.h"

HLE_FORCE("_ZN2nn5codec19HardwareOpusDecoderC1Ei", "hwopus service; replaced by the SDK software OpusDecoder (same IOpusDecoder virtual interface)",
          void, h_codec_HwOpusCtor, void *self, int option) {
    (void)option;
    static void (*soft_ctor)(void *);
    if (!soft_ctor && !(soft_ctor = guest_sym("_ZN2nn5codec11OpusDecoderC1Ev"))) die("missing the OpusDecoder constructor");
    soft_ctor(self);
}

// The C interface to the same hardware decoder (Tears of the Kingdom, SDK 20.5.22: GetHardwareOpusDecoderWorkBufferSize opens hwopus and aborts in sm::Initialize).
// Each call goes to the sdk's software C interface instead. The software decoder state lives in a host block kept per game decoder object (objmap), so the size of the
// game's HardwareOpusDecoderType does not matter; the game's work buffer is sized by GetOpusDecoderWorkBufferSize and handed to the software decoder as is.
#define SOFT_OPUS_STATE 0x200   // bytes for the software OpusDecoderType (larger than the SDK's)
static void *opus_fn(const char *name) { void *f = guest_sym(name); if (!f) die("sdk lacks %s", name); return f; }
// A HardwareOpusDecoder object's inner HardwareOpusDecoderType (this+8): the class's Initialize, DecodeInterleaved and Finalize hand it to the C functions. The constructor above made
// the object a software OpusDecoder, whose OpusDecoderType sits at the same this+8 (OpusDecoder::DecodeInterleaved: add x0, x0, #8), so such a state is the software state itself
static int opus_inner(const void *hw) {
    static uint8_t *vt; if (!vt) { uint8_t *t = guest_sym("_ZTVN2nn5codec11OpusDecoderE"); vt = t ? t + 0x10 : (uint8_t *)-1; }
    return *(uint8_t *const *)((const uint8_t *)hw - 8) == vt;
}
static void *opus_soft(const void *hw) { void *s = objmap_get(hw); if (!s && opus_inner(hw)) return (void *)hw; if (!s) die("Opus decoder %p was not initialized by the host", hw); return s; }
// DM_OPUS_GAME=1 (settings.tsv; set by a game's android.tsv): the single-stream C interface of the hardware decoder runs on the libopus that the game links into its own
// module, not on the sdk's. Why (Hogwarts Legacy): speech, music and cutscene audio all came out muffled through the sdk's decoder. main and sdk both export libopus's
// data tables under the plain libopus names (eMeans is 100 bytes of float in main, 25 bytes of int8 in sdk), and the loader binds each name to the first module in load
// order that defines it (loader.c), that is main. The sdk's fixed point decoder so read floating point tables. The game's own decoder goes with its own tables.
// Each decoder object keeps one host block in objmap: rate, channel count, and the libopus decoder state right after them. The switch acts only when a module other than
// sdk exports all four functions of own_opus_names; else the sdk path below stays (logged once).
enum { OWN_OPUS_SIZE, OWN_OPUS_INIT, OWN_OPUS_DECODE, OWN_OPUS_CTL, OWN_OPUS_FNS };
static const char *const own_opus_names[OWN_OPUS_FNS] = {"opus_decoder_get_size", "opus_decoder_init", "opus_decode", "opus_decoder_ctl"};
static void *own_opus_fn[OWN_OPUS_FNS];
static int own_opus_active;
struct own_opus { int rate, channels, ready, unused; _Alignas(16) unsigned char state[]; };
static void own_opus_resolve(void) {
    const char *e = getenv("DM_OPUS_GAME");
    if (!e || !atoi(e)) return;
    const char *owner = NULL;
    for (int i = 0; i < OWN_OPUS_FNS; i++) {
        void *f = guest_sym(own_opus_names[i]); module_t *m = f ? module_of(f) : NULL;
        if (!m || !strcmp(m->name, "sdk")) { LOG("codec: DM_OPUS_GAME: no game module exports %s; the sdk's software decoder stays", own_opus_names[i]); return; }
        own_opus_fn[i] = f; owner = m->name;
    }
    own_opus_active = 1;
    LOG("codec: DM_OPUS_GAME: the hardware Opus decoder runs on the libopus exported by %s", owner);
}
static int own_opus_on(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, own_opus_resolve); return own_opus_active; }
// The decoder block of hw, or NULL for a decoder the C interface did not initialize (the class path: its state is the software one at this+8, opus_inner)
static struct own_opus *own_opus_of(const void *hw) { return own_opus_on() && !opus_inner(hw) ? objmap_get(hw) : NULL; }
static int own_opus_init(void *hw, int rate, int ch) {
    int (*size_of)(int) = own_opus_fn[OWN_OPUS_SIZE]; int (*init)(void *, int32_t, int) = own_opus_fn[OWN_OPUS_INIT];
    free(objmap_del(hw));   // initialized again without a Finalize: a fresh decoder, as the sdk path reinitializes its state in place
    int bytes = size_of(ch);
    struct own_opus *d = calloc(1, sizeof *d + (size_t)(bytes > 0 ? bytes : 0));
    d->rate = rate; d->channels = ch;
    d->ready = bytes > 0 && init(d->state, rate, ch) == 0;
    objmap_put(hw, d);
    return d->ready ? 0 : 8;   // 8: what the sdk answers for a rate or channel count it does not take
}
// One packet as the sdk's DecodeOpusInterleaved takes it: an 8-byte header (the payload size, big-endian, then the encoder's final range), then the Opus payload.
// The sdk's results: 0 decoded, 6 the input is shorter than its header says, 4 libopus failed (or the decoder never initialized).
static int own_opus_decode(struct own_opus *d, size_t *consumed, int *samples, int16_t *out, size_t out_size, const uint8_t *in, size_t in_size) {
    if (!in || in_size < 8) return 6;
    uint32_t payload = 0;
    for (int i = 0; i < 4; i++) payload = payload << 8 | in[i];
    if (payload > in_size - 8) return 6;
    if (!d->ready) return 4;
    int (*decode)(void *, const uint8_t *, int32_t, int16_t *, int, int) = own_opus_fn[OWN_OPUS_DECODE];
    int frames = decode(d->state, in + 8, (int32_t)payload, out, (int)(out_size / sizeof(int16_t) / (size_t)d->channels), 0);
    if (frames < 0) return 4;
    if (consumed) *consumed = 8 + (size_t)payload;
    if (samples) *samples = frames;
    return 0;
}
HLE_FORCE("_ZN2nn5codec36GetHardwareOpusDecoderWorkBufferSizeEiii", "hwopus service; work buffer computed for the software decoder", size_t, h_codec_HwOpusWorkSize, int rate, int ch, int option) {
    (void)option; size_t (*f)(int, int) = opus_fn("_ZN2nn5codec28GetOpusDecoderWorkBufferSizeEii"); return f(rate, ch);
}
// SDK 11's form without the option (Big Brain Academy: Brain vs. Brain sizes its decoders with it early in nnMain, main+0x31f8e8; the SDK's own opens hwopus and aborts resolving the service)
HLE_FORCE("_ZN2nn5codec36GetHardwareOpusDecoderWorkBufferSizeEii", "hwopus service; work buffer computed for the software decoder (SDK 11 two-argument version)", size_t, h_codec_HwOpusWorkSize2,
          int rate, int ch) {
    size_t (*f)(int, int) = opus_fn("_ZN2nn5codec28GetOpusDecoderWorkBufferSizeEii"); return f(rate, ch);
}
HLE_FORCE("_ZN2nn5codec29InitializeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeEiiPvmi", "hwopus service; replaced by the software OpusDecoder", int, h_codec_HwOpusInit,
          void *hw, int rate, int ch, void *buf, size_t size, int option) {
    if (own_opus_on()) return own_opus_init(hw, rate, ch);
    (void)option; int (*f)(void *, int, int, void *, size_t) = opus_fn("_ZN2nn5codec21InitializeOpusDecoderEPNS0_15OpusDecoderTypeEiiPvm");
    void *s = objmap_get(hw); if (!s) { s = calloc(1, SOFT_OPUS_STATE); objmap_put(hw, s); }
    return f(s, rate, ch, buf, size);
}
HLE_FORCE("_ZN2nn5codec27FinalizeHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE", "hwopus service; software OpusDecoder", void, h_codec_HwOpusFini, void *hw) {
    if (own_opus_of(hw)) { free(objmap_del(hw)); return; }
    void (*f)(void *) = opus_fn("_ZN2nn5codec19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE");
    void *s = objmap_del(hw); if (s) { f(s); free(s); } else if (opus_inner(hw)) f(hw);
}
HLE_FORCE("_ZN2nn5codec32GetHardwareOpusDecoderSampleRateEPKNS0_23HardwareOpusDecoderTypeE", "hwopus service; software OpusDecoder", int, h_codec_HwOpusRate, const void *hw) {
    struct own_opus *d = own_opus_of(hw); if (d) return d->rate;
    int (*f)(const void *) = opus_fn("_ZN2nn5codec24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE"); return f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec34GetHardwareOpusDecoderChannelCountEPKNS0_23HardwareOpusDecoderTypeE", "hwopus service; software OpusDecoder", int, h_codec_HwOpusCh, const void *hw) {
    struct own_opus *d = own_opus_of(hw); if (d) return d->channels;
    int (*f)(const void *) = opus_fn("_ZN2nn5codec26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE"); return f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec24ResetHardwareOpusDecoderEPNS0_23HardwareOpusDecoderTypeE", "hwopus service; software OpusDecoder", void, h_codec_HwOpusReset, void *hw) {
    struct own_opus *d = own_opus_of(hw);
    if (d) { int (*ctl)(void *, int, ...) = own_opus_fn[OWN_OPUS_CTL]; if (d->ready) ctl(d->state, 4028); return; }   // 4028: OPUS_RESET_STATE
    void (*f)(void *) = opus_fn("_ZN2nn5codec16ResetOpusDecoderEPNS0_15OpusDecoderTypeE"); f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec33DecodeOpusInterleavedWithHardwareEPNS0_23HardwareOpusDecoderTypeEPmPiPsmPKvm", "hwopus service; software OpusDecoder", int, h_codec_HwOpusDecode,
          void *hw, size_t *consumed, int *samples, int16_t *out, size_t out_size, const void *in, size_t in_size) {
    struct own_opus *d = own_opus_of(hw); if (d) return own_opus_decode(d, consumed, samples, out, out_size, in, in_size);
    int (*f)(void *, size_t *, int *, int16_t *, size_t, const void *, size_t) = opus_fn("_ZN2nn5codec21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm");
    return f(opus_soft(hw), consumed, samples, out, out_size, in, in_size);
}
// The class's Initialize and Finalize, called directly (not through the vtable; BlazBlue Centralfiction, SDK 5.5). The SDK's Initialize hands this+8 to
// InitializeHardwareOpusDecoder, whose hook above kept the software state on the side, while the game then decoded through the vtable, that is the software OpusDecoder the
// constructor made, with its own state never set (opus_decode crashed on null, sdk+0x13fb40 from main+0x3670c). The SDK's Finalize releases the hwopus session at this+8
// itself, null here (sdk+0x14d3b4, main+0x382f8). Both go to the software class instead, so every way into the object (the vtable, these, the C functions on this+8
// through opus_soft) uses the one software state at this+8
HLE_FORCE("_ZN2nn5codec19HardwareOpusDecoder10InitializeEiiPvm", "hwopus service; the software OpusDecoder the constructor made is initialized", int, h_codec_HwOpusClassInit,
          void *self, int rate, int ch, void *buf, size_t size) {
    int (*f)(void *, int, int, void *, size_t) = opus_fn("_ZN2nn5codec11OpusDecoder10InitializeEiiPvm"); return f(self, rate, ch, buf, size);
}
HLE_FORCE("_ZN2nn5codec19HardwareOpusDecoder8FinalizeEv", "hwopus service; the software OpusDecoder the constructor made is finalized", void, h_codec_HwOpusClassFini, void *self) {
    void *hw = (uint8_t *)self + 8;
    if (objmap_get(hw)) { h_codec_HwOpusFini(hw); return; }
    void (*f)(void *) = opus_fn("_ZN2nn5codec11OpusDecoder8FinalizeEv"); f(self);
}

// nn::codec::HardwareOpusMultiStreamDecoder (Hyrule Warriors: Age of Calamity, SDK 9.6.0: its sound streams are multi-stream Opus): the same swap as HardwareOpusDecoder above.
// Both classes implement one interface: their 12 vtable slots match one by one (destructor×2, GetWorkBufferSize, IsInitialized, Initialize, Finalize, GetSampleRate, GetChannelCount,
// GetTotalStreamCount, GetStereoStreamCount, Reset, DecodeInterleaved); the hardware object is 0x48 bytes, the software one 0x38. Both destructors are a bare ret.
// Without it the game's KIDS resource loader never finished the first sound stream (asset/data/0x272c6efb.file) and the main thread waited for it forever (main+0x8d9bc8)
HLE_FORCE("_ZN2nn5codec30HardwareOpusMultiStreamDecoderC1Ei", "hwopus service; replaced by the SDK software OpusMultiStreamDecoder (same virtual interface)",
          void, h_codec_HwOpusMsCtor, void *self, int option) {
    (void)option; void (*f)(void *) = opus_fn("_ZN2nn5codec22OpusMultiStreamDecoderC1Ev"); f(self);
}
HLE_FORCE("_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiii", "hwopus service; work buffer computed for the software decoder", size_t, h_codec_HwOpusMsWorkSize,
          int rate, int ch, int streams, int stereo) {
    size_t (*f)(int, int, int, int) = opus_fn("_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii"); return f(rate, ch, streams, stereo);
}

// The C interface to the hardware multi-stream decoder (Unicorn Overlord, SDK 16.2.4: CRI's Opus streams; GetHardwareOpusMultiStreamDecoderWorkBufferSize opened hwopus and the
// game aborted in sm::Initialize at nnMain). The same swap as the single-stream C interface above: software state per game decoder object, the work buffer sized for the software decoder.
// The software OpusMultiStreamDecoderType is 0x28 bytes (InitializeOpusMultiStreamDecoder writes up to +0x24), well inside SOFT_OPUS_STATE.
HLE_FORCE("_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderWorkBufferSizeEiiiii", "hwopus service; work buffer computed for the software decoder", size_t, h_codec_HwOpusMsWorkSize5,
          int rate, int ch, int streams, int stereo, int option) {
    (void)option; size_t (*f)(int, int, int, int) = opus_fn("_ZN2nn5codec39GetOpusMultiStreamDecoderWorkBufferSizeEiiii"); return f(rate, ch, streams, stereo);
}
HLE_FORCE("_ZN2nn5codec40InitializeHardwareOpusMultiStreamDecoderEPNS0_34HardwareOpusMultiStreamDecoderTypeEiiiiPKhPvmi", "hwopus service; replaced by the software OpusMultiStreamDecoder",
          int, h_codec_HwOpusMsInit, void *hw, int rate, int ch, int streams, int stereo, const uint8_t *mapping, void *buf, size_t size, int option) {
    (void)option; int (*f)(void *, int, int, int, int, const uint8_t *, void *, size_t) = opus_fn("_ZN2nn5codec32InitializeOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeEiiiiPKhPvm");
    void *s = objmap_get(hw); if (!s) { s = calloc(1, SOFT_OPUS_STATE); objmap_put(hw, s); }
    return f(s, rate, ch, streams, stereo, mapping, buf, size);
}
HLE_FORCE("_ZN2nn5codec38FinalizeHardwareOpusMultiStreamDecoderEPNS0_34HardwareOpusMultiStreamDecoderTypeE", "hwopus service; software OpusMultiStreamDecoder", void, h_codec_HwOpusMsFini, void *hw) {
    void (*f)(void *) = opus_fn("_ZN2nn5codec30FinalizeOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeE");
    void *s = objmap_del(hw); if (s) { f(s); free(s); }
}
HLE_FORCE("_ZN2nn5codec43GetHardwareOpusMultiStreamDecoderSampleRateEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", "hwopus service; software OpusMultiStreamDecoder", int, h_codec_HwOpusMsRate, const void *hw) {
    int (*f)(const void *) = opus_fn("_ZN2nn5codec35GetOpusMultiStreamDecoderSampleRateEPKNS0_26OpusMultiStreamDecoderTypeE"); return f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec45GetHardwareOpusMultiStreamDecoderChannelCountEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", "hwopus service; software OpusMultiStreamDecoder", int, h_codec_HwOpusMsCh, const void *hw) {
    int (*f)(const void *) = opus_fn("_ZN2nn5codec37GetOpusMultiStreamDecoderChannelCountEPKNS0_26OpusMultiStreamDecoderTypeE"); return f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec49GetHardwareOpusMultiStreamDecoderTotalStreamCountEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", "hwopus service; software OpusMultiStreamDecoder", int, h_codec_HwOpusMsTotal, const void *hw) {
    int (*f)(const void *) = opus_fn("_ZN2nn5codec41GetOpusMultiStreamDecoderTotalStreamCountEPKNS0_26OpusMultiStreamDecoderTypeE"); return f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec50GetHardwareOpusMultiStreamDecoderStereoStreamCountEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", "hwopus service; software OpusMultiStreamDecoder", int, h_codec_HwOpusMsStereo, const void *hw) {
    int (*f)(const void *) = opus_fn("_ZN2nn5codec42GetOpusMultiStreamDecoderStereoStreamCountEPKNS0_26OpusMultiStreamDecoderTypeE"); return f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec35ResetHardwareOpusMultiStreamDecoderEPNS0_34HardwareOpusMultiStreamDecoderTypeE", "hwopus service; software OpusMultiStreamDecoder", void, h_codec_HwOpusMsReset, void *hw) {
    void (*f)(void *) = opus_fn("_ZN2nn5codec27ResetOpusMultiStreamDecoderEPNS0_26OpusMultiStreamDecoderTypeE"); f(opus_soft(hw));
}
HLE_FORCE("_ZN2nn5codec44DecodeOpusMultiStreamInterleavedWithHardwareEPNS0_34HardwareOpusMultiStreamDecoderTypeEPmPiPsmPKvm", "hwopus service; software OpusMultiStreamDecoder", int, h_codec_HwOpusMsDecode,
          void *hw, size_t *consumed, int *samples, int16_t *out, size_t out_size, const void *in, size_t in_size) {
    int (*f)(void *, size_t *, int *, int16_t *, size_t, const void *, size_t) = opus_fn("_ZN2nn5codec32DecodeOpusMultiStreamInterleavedEPNS0_26OpusMultiStreamDecoderTypeEPmPiPsmPKvm");
    return f(opus_soft(hw), consumed, samples, out, out_size, in, in_size);
}
// The hardware's decode time of the last frame (nn::TimeSpan); the software decoder runs inline on the caller's thread, so none is reported
HLE_FORCE("_ZN2nn5codec47GetHardwareOpusMultiStreamDecoderProcessingTimeEPKNS0_34HardwareOpusMultiStreamDecoderTypeE", "hwopus service; no hardware decode time", int64_t, h_codec_HwOpusMsTime, const void *hw) {
    (void)hw; return 0;
}
