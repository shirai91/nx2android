// ---------------- programs and pipelines ----------------
static uint64_t key64(const uint8_t k[8]) { uint64_t v = 0; for (int i = 0; i < 8; i++) v = v << 8 | k[i]; return v; }
// DM_NVN_SHDUMP (debugging; hle_nvn.c then keeps each program's control sections): a shader missing from the bundle is written to <files>/shader_<key>.bin as its 0x880-byte
// control section followed by its code area (control +0x704 bytes), so it can be looked for in the game files (Xenoblade Chronicles 3's title had one such program)
static void shader_dump(const prog_t *p, unsigned i, uint64_t kk) {
    static int on = -1; if (on < 0) on = getenv("DM_NVN_SHDUMP") != NULL;
    if (!on || i >= p->nstage || !p->sd[i].control || !p->sd[i].data) return;
    uint32_t ncode; memcpy(&ncode, (const uint8_t *)p->sd[i].control + 0x704, 4);
    const char *dir = getenv("DM_ROOT"); char path[1024]; snprintf(path, sizeof path, "%s/shader_%016llx.bin", dir ? dir : ".", (unsigned long long)kk);
    FILE *f = fopen(path, "wb"); if (!f) return;
    fwrite(p->sd[i].control, 1, 0x880, f); if (ncode < (1u << 24)) fwrite((const void *)(uintptr_t)p->sd[i].data, 1, ncode, f); fclose(f);
    VKLOG("shader %016llx written to %s", (unsigned long long)kk, path);
}
static void bind_program(const p_bind_program *bp) {
    // NVN binds by stage mask (vertex 1, fragment 2, geometry 4, tessellation 8 / 0x10, compute 0x20): only the masked stages change, so a game that keeps
    // its vertex and fragment shaders in programs of their own (NEO, AI: THE SOMNIUM FILES) binds them one after the other and draws with both.
    // prog_key's index is the position in the program's shader array (as the game passed them to SetShaders), not the stage: the stage is the bundle's.
    int vk_shader_stage(uint64_t key);
    uint32_t mask = bp->stages ? (uint32_t)bp->stages & 0x3f : 0x3f;
    // On Maxwell 3D hardware, VertexB is not disabled when binding a non-NULL program that carries non-vertex graphics stages but no vertex stage
    // (e.g. nn::gfx without separation passing ALL_GRAPHICS_BITS for a fragment-only program, as in planetarian): keep the previous vertex stage
    // unless bp->prog is NULL, supplies a vertex stage, has no non-vertex graphics stage (empty/compute-only), or has an unmapped stage.
    vkshader_t *prev_vs = bp->prog ? S.sh[0] : NULL;
    int got_vs = 0, got_gfx = 0, missed = 0;
    for (int st = 0; st < 6; st++) if (mask >> st & 1) S.sh[st] = NULL;
    S.prog = bp->prog;
    if (S.prog) for (unsigned i = 0; i < 6; i++) {
        uint8_t k[8]; if (!prog_key(S.prog, i, k)) break;
        uint64_t kk = key64(k); int st = kk ? vk_shader_stage(kk) : -1;
        if (kk && st < 0) {   // the draw or dispatch is skipped. Logged once per shader (the first 16 binds were 4 shaders of Xenoblade Chronicles 3 over and over, which hid others)
            missed = 1;
            static uint64_t seen[256]; static int nseen; int known = 0; for (int j = 0; j < nseen; j++) if (seen[j] == kk) { known = 1; break; }
            if (!known && nseen < 256) { seen[nseen++] = kk; void vk_shader_missing(uint64_t key); vk_shader_missing(kk); shader_dump(S.prog, i, kk); } }
        if (st < 0 || st > 5 || !(mask >> st & 1)) continue;
        S.sh[st] = vk_shader(kk, st);
        if (st == 0) got_vs = 1;
        else if (st < 5) got_gfx = 1;
    }
    if (bp->prog && (mask & 1) && !got_vs && !missed && got_gfx && prev_vs) S.sh[0] = prev_vs;
    S.prog_ok = S.sh[0] || S.sh[5];   // a vertex-only program draws depth only (prepare_draw)
}
typedef struct {
    uint64_t key[3]; uint32_t topo, restart, raster_discard, cull, front, mode, depth_clamp, bias_en, debug_mode;
    uint32_t dt, dw, df, st, sf[2], sfail[2], szfail[2], szpass[2];
    uint32_t nattr; struct { uint32_t loc, binding, fmt, off; } attr[16];
    uint32_t nbind; struct { uint32_t binding, stride, rate, divisor; } bind[17];
    uint32_t ncol, cfmt[8], dfmt, samples, a2c, blend_en, logic_en, logic_op, wmask[8];
    struct { uint32_t src, dst, srca, dsta, eq, eqa; } bl[8];
    uint32_t clip_neg1, alt, fdz, dual, gs_split;   // fdz: fragment depth; dual: dual-source blending; gs_split: separated geometry effects/rasterization
    uint64_t um[3], im[3];   // each stage's sampled bindings given integer views (vk_shader_module)
    uint32_t atest, aref;    // NVN alpha test (DM_VK_ALPHA_TEST): function NEVER 1 .. GEQUAL 7, 0 off; aref: always 0 (the reference is a push constant; it was its float bits)
} pkey;
static nvn_hmap g_pipes = {.klen = sizeof(pkey)}; static pthread_mutex_t g_pipe_mu = PTHREAD_MUTEX_INITIALIZER;   // the replay thread and the prewarm threads
static VkPipeline build_pipeline(const pkey *k, VkPipelineLayout layout, vkshader_t *const stg[3]);
static void pipe_record(const pkey *k);
static void program_ahead_take(const pkey *key);
// The last key and its pipeline (the replay thread's only; pipelines are never dropped): runs of draws with one pipeline skip the 992-byte hash and the lock
static pkey g_last_k; static VkPipeline g_last_p;
// Pipelines built in the background. A pipeline met for the first time costs the driver's compile on the replay thread, 20-35 ms each on Adreno 830 (no pipeline
// libraries there): in Super Mario Odyssey the first cap throw at a breakable object, the first swim, made 2-7 new pipelines a frame (175 ms frames, seen as 40, 30
// fps or lower for a moment), then never again in that run; the prewarm (below) covers what an earlier run met. A draw whose pipeline does not exist yet is queued for
// a background thread and left out until it is built, a few frames, when every target of its pass was drawn in each of the two presents before: a target drawn every
// frame shows it a few frames late. Not two presents at any time: an image kept from the title screen and drawn once at a scene's load lost SMO's fog for the run. A target drawn for the first time (an environment map made once) builds at once, as a draw left out there would stay missing, and so
// do rasterizer-discard and transform-feedback draws (they write memory later draws read). Age goes by the image: counted by size and format instead, SMO's first scene
// after Resume lost its coin counter and tutorial movie for good and showed the Cap Kingdom fog unparted (targets drawn once, in classes the title screen had aged).
// So a capture's new full-screen targets still build at once (SMO's first frog capture: 33 pipelines, two 300 ms frames, once). So do passes into a linear render target:
// the CPU reads it (lin_back), and SMO's fog wave solver feeds what it reads into the next step, so one step left out lost the Cap Kingdom fog for the run.
// DM_VK_ASYNC_PIPE=0 (live): every pipeline is built at once
// DM_VK_SYNC_PIPE_MS=N (live, a profile's): once the builds kept on the replay thread in one present took N ms, a young target's draws go to the background threads too.
// Fate/Samurai Remnant opened a scene with 22 new pipelines into fresh 400x225 targets: one 1990 ms frame (45-415 ms a build on Turnip, about 88 on average). The
// cost of the cap: a target drawn only in that present keeps its missing draws (`young target … drawn in 3 presents in a row since` logs the ones redrawn)
// DM_VK_SYNC_PIPE_SPAN_MS=N (live, a profile's; with DM_VK_SYNC_PIPE_MS): the budget covers the builds of the last N ms instead of one present. The per-present
// budget is checked before a build, so each present still kept one: Fate's new skinning variants took about 500 ms a build on Turnip, one in each of 3-4 presents
// in a row (a 1257 ms and a 518 ms frame back to back, no `budget spent` logged)
static int sync_pipe_live(uint64_t now) { return g_sync_pipe_span_ns ? now - g_sync_pipe_t0 < g_sync_pipe_span_ns : g_sync_pipe_frame == g_tex_frame; }
#define PIPE_PENDING ((VkPipeline)(uintptr_t)2)
enum { APQ = 256 };
static pkey g_apq[APQ]; static int g_apq_h, g_apq_t, g_apq_on;   // queued keys (a draw left out counts as skipped for no pipeline)
static pthread_mutex_t g_apq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_apq_cv = PTHREAD_COND_INITIALIZER;
static void *async_pipe_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk async pipe");
    for (;;) {
        pthread_mutex_lock(&g_apq_mu); while (g_apq_h == g_apq_t) pthread_cond_wait(&g_apq_cv, &g_apq_mu);
        pkey k = g_apq[g_apq_t % APQ]; g_apq_t++; pthread_mutex_unlock(&g_apq_mu);
        vkshader_t *stg[3] = {0}; VkPipeline p = (VkPipeline)1;
        for (int s = 0; s < 3; s++) if (k.key[s] && !(s == 1 && k.raster_discard)) stg[s] = vk_shader(k.key[s], s);
        if (stg[0]) { VkDescriptorSetLayout dsl[5] = {0}; int nsets = 0;
            for (int s = 0; s < 3; s++) if (stg[s]) { dsl[stg[s]->set] = stg[s]->dsl; if (stg[s]->set + 1 > nsets) nsets = stg[s]->set + 1; }
            uint64_t t0 = tick(); p = build_pipeline(&k, vk_pipeline_layout(dsl, nsets), stg);
            { static int n; if (n++ < 6) VKLOG("pipeline built in the background in %.1f ms (shaders %016llx %016llx)", (tick() - t0) / 1e6, (unsigned long long)k.key[0], (unsigned long long)k.key[1]); } }
        pthread_mutex_lock(&g_pipe_mu);
        VkPipeline had = nvn_hm_get(&g_pipes, &k);
        if (had && had != PIPE_PENDING) { if (p != (void *)1) vkDestroyPipeline(V.dev, p, NULL); }   // a prewarm thread made it meanwhile (as graphics_pipeline does: the one in the table may be bound already, the new one goes)
        else { nvn_hm_put(&g_pipes, &k, p); if (p != (void *)1) pipe_record(&k); }
        pthread_mutex_unlock(&g_pipe_mu);
    }
    return NULL;
}
// DM_VK_SYNC_PIPE_FLAT=1 (live, a profile's): a new pipeline of a pass without a depth attachment is built at once, whatever the age of its targets. Such passes put the
// picture together (post-processing, the scene copied under the UI), and one draw left out loses the whole picture, not one object: on a clean start Atelier Ryza 3
// showed its UI smeared over a black scene for 0.8 s when the field opened. The scene's own objects (passes with depth) still come from the background threads
static int async_pipe(const pkey *k) {   // 1: queued (the draw is left out); under nothing (takes g_pipe_mu)
    if (!g_async_pipe || k->raster_discard || (S.sh[0] && S.sh[0]->xfb) || (S.sh[2] && S.sh[2]->xfb)) return 0;
    for (int i = 0; i < S.ncol && i < 8; i++) if (S.rt_has_col[i] && (S.rt_col[i].d.flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET)) return 0;   // (the CPU reads it: lin_back)
    if (g_sync_pipe_flat && !P_att[8].im) return 0;
    int natt = 0, young = 0; for (int i = 0; i < 9; i++) { vkimg_t *a = P_att[i].im; if (!a) continue; natt++; if (a->rt_frames < 3) {
            if (g_sync_pipe_ns && g_sync_pipe_ns_used >= g_sync_pipe_ns && sync_pipe_live(tick())) { young = 1; continue; }   // over the budget
            if (g_prof_on) { static int n; if (n++ < 300) VKLOG("pipeline built here: attachment %d %ux%u nvn format %#x drawn in %llu presents in a row (shaders %016llx %016llx)", i, a->w, a->h, a->nvn_format, (unsigned long long)a->rt_frames, (unsigned long long)k->key[0], (unsigned long long)k->key[1]); }
            return 0; } }   // (counted in this present too)
    if (!natt) return 0;
    if (young) { for (int i = 0; i < 9; i++) { vkimg_t *a = P_att[i].im; if (a && a->rt_frames < 3 && !a->rt_left_out) a->rt_left_out = 1; }
        static int n; if (n++ < 50) VKLOG("present %llu: sync pipeline budget spent (%.0f ms), a young target's draw goes to the background threads", (unsigned long long)g_tex_frame, g_sync_pipe_ns_used / 1e6); }
    pthread_mutex_lock(&g_apq_mu);
    if (!g_apq_on) { g_apq_on = 1; for (int i = 0; i < 2; i++) { pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED); pthread_create(&t, &a, async_pipe_thread, NULL); pthread_attr_destroy(&a); } }
    int ok = g_apq_h - g_apq_t < APQ; if (ok) { g_apq[g_apq_h % APQ] = *k; g_apq_h++; pthread_cond_signal(&g_apq_cv); }
    pthread_mutex_unlock(&g_apq_mu);
    if (ok) { pthread_mutex_lock(&g_pipe_mu); if (!nvn_hm_get(&g_pipes, k)) nvn_hm_put(&g_pipes, k, PIPE_PENDING); pthread_mutex_unlock(&g_pipe_mu); }
    return ok;
}
static VkPipeline graphics_pipeline(const pkey *k, VkPipelineLayout layout) {
    if (g_last_p && !memcmp(k, &g_last_k, sizeof *k)) return g_last_p == (void *)1 ? VK_NULL_HANDLE : g_last_p;
    // The pipelines of the last few hundred keys, in front of the locked map: where materials alternate the one-entry memo above misses most draws, and each miss
    // took the mutex and the map's hash of the whole key (Donkey Kong Bananza's hub on an Odin 3: nvn_hm_get 2.6 % of the replay thread). One slot a hash of a few
    // of the key's words; a hit compares the whole key. Pipelines in the map are never dropped and only the replay thread reads these. DM_VK_PIPE_FRONT=0 (start-up): off
    static struct { pkey k; VkPipeline p; } *fc; static int fc_on = -1;
    if (fc_on < 0) { const char *e = getenv("DM_VK_PIPE_FRONT"); fc_on = !(e && *e == '0') && (fc = calloc(256, sizeof *fc)) != NULL; }
    const uint64_t *kw = (const uint64_t *)(const void *)k; const size_t nkw = sizeof *k / 8;
    unsigned fi = (unsigned)(((k->key[0] ^ k->key[1] * 3 ^ k->key[2] * 5 ^ kw[3] * 7 ^ kw[nkw / 4] * 11 ^ kw[nkw / 2] * 13 ^ kw[nkw - 1] * 17) * 0x9E3779B97F4A7C15ull) >> 56);
    if (fc_on && fc[fi].p && !memcmp(k, &fc[fi].k, sizeof *k)) { g_last_k = *k; g_last_p = fc[fi].p; return fc[fi].p == (void *)1 ? VK_NULL_HANDLE : fc[fi].p; }
    pthread_mutex_lock(&g_pipe_mu); VkPipeline p = nvn_hm_get(&g_pipes, k); pthread_mutex_unlock(&g_pipe_mu);
    if (p == PIPE_PENDING) return VK_NULL_HANDLE;
    if (p) { g_last_k = *k; g_last_p = p; if (fc_on) { fc[fi].k = *k; fc[fi].p = p; } return p == (void *)1 ? VK_NULL_HANDLE : p; }
    if (async_pipe(k)) return VK_NULL_HANDLE;
    vkshader_t *stg[3] = {S.sh[0], S.sh[1], S.sh[2]};
    program_ahead_take(k);
    uint64_t tb = tick(); p = build_pipeline(k, layout, stg); uint64_t tn = tick() - tb; if (g_prof_on) g_prof_ns[0] += tn;   // (build_pipeline counts it in g_vkst.pipes_built)
    { static uint64_t n, sum, mx, last; n++; sum += tn; if (tn > mx) mx = tn;   // what the first draws cost in the middle of play: a line at most every 5 s
      if (tb - last > 5000000000ull) { last = tb; VKLOG("pipelines built on the replay thread so far: %llu in %.0f ms, longest %.1f ms", (unsigned long long)n, sum / 1e6, mx / 1e6); } }
    if (g_sync_pipe_ns) { if (!sync_pipe_live(tb)) { g_sync_pipe_frame = g_tex_frame; g_sync_pipe_t0 = tb; g_sync_pipe_ns_used = 0; } g_sync_pipe_ns_used += tick() - tb; }
    pthread_mutex_lock(&g_pipe_mu);
    VkPipeline had = nvn_hm_get(&g_pipes, k);
    if (had) { if (p != (void *)1) vkDestroyPipeline(V.dev, p, NULL); p = had; }   // a prewarm thread made it meanwhile
    else { nvn_hm_put(&g_pipes, k, p); if (p != (void *)1) pipe_record(k); }
    pthread_mutex_unlock(&g_pipe_mu);
    return p == (void *)1 ? VK_NULL_HANDLE : p;
}
// ---- pipeline prewarm: every pipeline the game needed is recorded (DM_ROOT/vk_pipelines.bin) and made again at the next boot on background
// threads, before the game reaches it, so a scene seen once never stalls a frame on a pipeline compile again (the driver's compile, not the
// pipeline cache's lookup, is the cost: tens of milliseconds per pipeline on Adreno). DM_VK_NOPREWARM=1 turns it off.
#define PIPE_MAGIC 0x34455050u   // "PPE4"; the alpha test (atest, aref) is in the key. PPE3: geometry effects/rasterization have separate pipeline keys
// debug_mode shifted the key's fields without changing its padded size; PPE1 prewarm records otherwise decoded as 76 colour targets and crashed Adreno at startup.
static FILE *g_prec;
// The records are written by a thread of their own: a flush to the app's files folder (FUSE) took tens of milliseconds, and made under g_pipe_mu it held up the replay's
// pipeline lookups (a 66 ms frame with no pipeline built in it)
enum { PREC_Q = 64 };
static pkey g_precq[PREC_Q]; static int g_precq_n, g_precw_on; static pthread_mutex_t g_precq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_precq_cv = PTHREAD_COND_INITIALIZER;
static void *pipe_record_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk pipe record"); static pkey b[PREC_Q];
    for (;;) {
        pthread_mutex_lock(&g_precq_mu); while (!g_precq_n) pthread_cond_wait(&g_precq_cv, &g_precq_mu);
        int n = g_precq_n; memcpy(b, g_precq, sizeof *b * (size_t)n); g_precq_n = 0; pthread_mutex_unlock(&g_precq_mu);
        fwrite(b, sizeof *b, (size_t)n, g_prec); fflush(g_prec);
    }
    return NULL;
}
// The keys the record already holds (read at start, or recorded since). A pipeline the game met before the prewarm reached it was recorded again at every start:
// the Thor's Pokopia record had grown to 33,935 records of 1,158 distinct pipelines (one 435 times), all read, rewritten and walked at each boot (23 Nov)
static nvn_hmap g_rec_seen = {.klen = sizeof(pkey)};   // (under g_precq_mu once the record thread runs)
static void pipe_record(const pkey *k) {   // (under g_pipe_mu: only queued here)
    if (!g_prec || k->alt) return;   // DM_VK_SPV_ALT's pipelines are a debugging run's own
    pthread_mutex_lock(&g_precq_mu);
    if (nvn_hm_get(&g_rec_seen, k)) { pthread_mutex_unlock(&g_precq_mu); return; }
    nvn_hm_put(&g_rec_seen, k, (void *)1);
    if (!g_precw_on) { g_precw_on = 1; pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED); pthread_create(&t, &a, pipe_record_thread, NULL); pthread_attr_destroy(&a); }
    if (g_precq_n < PREC_Q) g_precq[g_precq_n++] = *k;   // (a full queue drops the record: that pipeline is only not prewarmed next time)
    pthread_cond_signal(&g_precq_cv); pthread_mutex_unlock(&g_precq_mu);
}
// Records of earlier hosts, converted on load so a host update keeps what a device met (23 Nov). PPE3 (1000-byte keys): no atest / aref at the end (#725);
// PPE2 (992-byte keys): no gs_split, so um/im sat at 944; PPE1 (992 bytes too): no debug_mode either, so the fields after bias_en sat 4 bytes earlier (b925ca9).
// Each checked against the trees that wrote them.
#define PIPE_MAGIC_PPE1 0x31455050u
#define PIPE_MAGIC_PPE2 0x32455050u
#define PIPE_MAGIC_PPE3 0x33455050u
_Static_assert(__builtin_offsetof(pkey, debug_mode) == 56 && __builtin_offsetof(pkey, gs_split) == 944 && __builtin_offsetof(pkey, um) == 952 &&
               __builtin_offsetof(pkey, atest) == 1000 && sizeof(pkey) == 1008, "pkey changed: update pipe_upgrade's PPE1 / PPE2 / PPE3 offsets and PIPE_MAGIC");
static size_t pipe_old_size(uint32_t magic) { return magic == PIPE_MAGIC_PPE3 ? 1000 : magic == PIPE_MAGIC_PPE1 || magic == PIPE_MAGIC_PPE2 ? 992 : 0; }
static void pipe_upgrade(uint32_t magic, const uint8_t *o, pkey *k) {   // a record of an earlier host (pipe_old_size bytes) as this host's key (new fields 0: alpha test off)
    uint8_t *n = (uint8_t *)k; memset(n, 0, sizeof *k);
    if (magic == PIPE_MAGIC_PPE3) memcpy(n, o, 1000);
    else if (magic == PIPE_MAGIC_PPE2) { memcpy(n, o, 944); memcpy(n + 952, o + 944, 48); }
    else { memcpy(n, o, 56); memcpy(n + 60, o + 56, 884); memcpy(n + 952, o + 944, 48); }   // PPE1
}
// Appends a record file's keys that are not in g_rec_seen to *arr; returns how many records it held. A torn last record is left out (fread stops there), and so is a
// key that does not decode sanely (counted in *bad): build_pipeline loops over nattr / nbind / ncol into fixed stack arrays (16 / 17 / 8), and the file can come from an
// older host (converted) or from porter --pipelines, which checks only the magic. The rule is devtools/pipeline_seed.py's sane(): a vertex shader, counts within the
// arrays, a sample count of 0, 1, 2, 4, 8 or 16
static size_t pipe_load(const char *path, pkey **arr, size_t *n, size_t *cap, uint32_t *magic, size_t *bad) {
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    uint32_t fh[2] = {0}; size_t got = 0, ks = 0; uint8_t buf[sizeof(pkey)];
    if (fread(fh, sizeof fh, 1, f) == 1) ks = fh[0] == PIPE_MAGIC && fh[1] == sizeof(pkey) ? sizeof(pkey) : pipe_old_size(fh[0]) && fh[1] == pipe_old_size(fh[0]) ? fh[1] : 0;
    if (magic) *magic = fh[0];
    while (ks && fread(buf, ks, 1, f) == 1) {
        pkey k; if (ks == sizeof(pkey)) memcpy(&k, buf, sizeof k); else pipe_upgrade(fh[0], buf, &k);
        got++; k.aref = 0;   // a record for each reference value, from before it was a push constant: one pipeline now
        if (!k.key[0] || k.nattr > 16 || k.nbind > 17 || k.ncol > 8 || k.samples > 16 || (k.samples & (k.samples - 1))) { (*bad)++; continue; }
        if (nvn_hm_get(&g_rec_seen, &k)) continue;
        nvn_hm_put(&g_rec_seen, &k, (void *)1);
        if (*n == *cap) { size_t c = *cap ? *cap * 2 : 1024; pkey *a = realloc(*arr, c * sizeof(pkey)); if (!a) break; *arr = a; *cap = c; }
        (*arr)[(*n)++] = k;
    }
    fclose(f); return got;
}
static pkey *g_pw; static size_t g_pw_n; static volatile size_t g_pw_next, g_pw_done, g_pw_had, g_pw_skip, g_pw_left; static int g_pw_wait; static uint64_t g_pw_t0;
static void *prewarm_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk prewarm");
    if (!g_pw_wait) setpriority(PRIO_PROCESS, 0, 10);   // below the game's threads: prewarm uses idle cores (DM_VK_PREWARM_WAIT: the game waits for it, so it takes them all)
    for (;;) {
        size_t i = __atomic_fetch_add(&g_pw_next, 1, __ATOMIC_RELAXED); if (i >= g_pw_n) break;
        const pkey *k = &g_pw[i];
        pthread_mutex_lock(&g_pipe_mu); int have = nvn_hm_get(&g_pipes, k) != NULL; pthread_mutex_unlock(&g_pipe_mu);
        if (have) { __atomic_add_fetch(&g_pw_had, 1, __ATOMIC_RELAXED); goto next; }
        vkshader_t *stg[3] = {0}; int ok = 1;
        for (int s = 0; s < 3; s++) if (k->key[s] && !(s == 1 && k->raster_discard)) { stg[s] = vk_shader(k->key[s], s); if (!stg[s]) ok = 0; }
        if (!ok || !stg[0]) { __atomic_add_fetch(&g_pw_skip, 1, __ATOMIC_RELAXED); goto next; }   // a shader no longer in the bundle (an older port's key)
        VkDescriptorSetLayout dsl[5] = {0}; int nsets = 0;
        for (int s = 0; s < 3; s++) if (stg[s]) { dsl[stg[s]->set] = stg[s]->dsl; if (stg[s]->set + 1 > nsets) nsets = stg[s]->set + 1; }
        VkPipeline p = build_pipeline(k, vk_pipeline_layout(dsl, nsets), stg);
        pthread_mutex_lock(&g_pipe_mu);
        if (!nvn_hm_get(&g_pipes, k)) nvn_hm_put(&g_pipes, k, p); else if (p != (void *)1) vkDestroyPipeline(V.dev, p, NULL);
        pthread_mutex_unlock(&g_pipe_mu);
        { size_t d = __atomic_add_fetch(&g_pw_done, 1, __ATOMIC_RELAXED); if (d % 500 == 0) VKLOG("prewarm: %zu of %zu pipelines built", d, g_pw_n); }
    next:   // the last record looked at says how the prewarm went: every record counted once, as built, already there (the game met it first) or skipped
        if (__atomic_sub_fetch(&g_pw_left, 1, __ATOMIC_ACQ_REL) == 0)
            VKLOG("prewarm: done in %.1f s: %zu built, %zu already there, %zu skipped (a shader not in the bundle)", (tick() - g_pw_t0) / 1e9, g_pw_done, g_pw_had, g_pw_skip);
    }
    return NULL;
}
static void prewarm_start(void) {
    const char *root = getenv("DM_ROOT"); if (!root) return;
    char path[1024], seed[1024]; snprintf(path, sizeof path, "%s/vk_pipelines.bin", root); snprintf(seed, sizeof seed, "%s/vk_pipelines.seed.bin", root);
    uint32_t hdr[2] = {PIPE_MAGIC, (uint32_t)sizeof(pkey)}, magic = 0; size_t cap = 0, bad = 0, sbad = 0;
    // the device's own record, then a starter list a port can carry (vk_pipelines.seed.bin: the distinct records of other devices' runs, porter --pipelines), each key once
    size_t rd = pipe_load(path, &g_pw, &g_pw_n, &cap, &magic, &bad), own = g_pw_n, sd = pipe_load(seed, &g_pw, &g_pw_n, &cap, NULL, &sbad);
    if (rd && (rd != own || magic != PIPE_MAGIC)) VKLOG("prewarm: the record held %zu records, %zu distinct%s", rd, own, magic == PIPE_MAGIC ? "" : magic == PIPE_MAGIC_PPE3 ? " (PPE3, converted)" : magic == PIPE_MAGIC_PPE2 ? " (PPE2, converted)" : " (PPE1, converted)");
    if (sd) VKLOG("prewarm: starter list %s: %zu records, %zu not met on this device yet", seed, sd, g_pw_n - own);
    if (bad || sbad) LOG("[RED] [vk] prewarm: left out %zu of the device's records and %zu of the starter list's: their counts do not decode sanely (a damaged file or another host's)", bad, sbad);
    // rewrite the file with the distinct records (dropping a torn last record, duplicates and the keys left out), then append to it
    g_prec = fopen(path, "wb"); if (g_prec) { fwrite(hdr, sizeof hdr, 1, g_prec); if (g_pw_n) fwrite(g_pw, sizeof(pkey), g_pw_n, g_prec); fflush(g_prec); }
    if (!g_pw_n || getenv("DM_VK_NOPREWARM")) { VKLOG("prewarm: %zu pipelines recorded%s", g_pw_n, g_pw_n ? ", off (DM_VK_NOPREWARM)" : ""); return; }
    // DM_VK_PREWARM_WAIT=<s>: the first frame waits up to s seconds while every core builds the records (a few seconds once the driver's pipeline cache holds them:
    // Pokemon Sword's 139 took 42 ms), so places met before draw whole from the start; past s the rest goes on in the background as without it
    const char *w = getenv("DM_VK_PREWARM_WAIT"); double wait_s = w ? atof(w) : 0; g_pw_wait = wait_s > 0;
    long nc = sysconf(_SC_NPROCESSORS_ONLN); int nt = g_pw_wait ? (nc > 1 ? (int)nc : 1) : nc >= 8 ? 3 : nc >= 4 ? 2 : 1;
    g_pw_left = g_pw_n; g_pw_t0 = tick();
    VKLOG("prewarm: %zu recorded pipelines on %d threads%s", g_pw_n, nt, g_pw_wait ? " (the first frame waits for them)" : "");
    for (int i = 0; i < nt; i++) { pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED); pthread_create(&t, &a, prewarm_thread, NULL); pthread_attr_destroy(&a); }
    if (g_pw_wait) {
        uint64_t limit = (uint64_t)(wait_s * 1e9);
        while (__atomic_load_n(&g_pw_left, __ATOMIC_ACQUIRE) && tick() - g_pw_t0 < limit) usleep(5000);
        size_t left = __atomic_load_n(&g_pw_left, __ATOMIC_ACQUIRE);
        VKLOG("prewarm: the first frame waited %.1f s%s", (tick() - g_pw_t0) / 1e9, left ? "; the rest goes on in the background (at the game's priority)" : "");
    }
}
// ---- the game's programs compiled before play (DM_VK_PROGRAM_PREP=1, a profile's, start-up; porter puts the list, vk_programs.bin, into the data pack). The record above
// covers what this device met before; the first visit to a place still built its pipelines in the middle of play. Animal Crossing: New Horizons (which needs
// DM_VK_ASYNC_PIPE=0: a draw left out flashes black) built 393 of them on the replay thread in its first 217 s on a Snapdragon 8 Gen 2, 16 s in all, up to 2,013 ms in one
// frame. Nearly all of a build is the compile of the two shaders, which the draw's other state hardly changes: with them in the driver's pipeline cache the same build took
// 0.05 ms instead of 46 (Turnip). So every vertex + fragment pair of the game's shader files is built once into a pipeline with a plain state, which is thrown away; V.pcache
// keeps the compiled shaders. It runs once for each driver, on every core, while the game is held with a panel that shows the progress (front_android.c dm_prep_progress);
// the player can go on at once (the rest then runs below the game's threads). No draw is left out or drawn differently, whatever the outcome here.
#define PROGRAMS_MAGIC 0x31475250u   // "PRG1", the number of pairs, then the pairs (vertex key, fragment key; porter/pipeline.py programs_file)
static uint64_t (*g_prep)[2]; static size_t g_prep_n; static size_t g_prep_next, g_prep_left; static uint64_t g_prep_t0; static uint8_t g_prep_hash[32], *g_prep_mark;   // g_prep_mark: vk_prep_begin
#define PREP_CACHE_MAX (192u << 20)   // a long list ends here: a cache over PCACHE_MAX_BYTES (256 MB) is not saved at all, and play adds to it (about 28 KB a pair with Turnip)
static _Atomic size_t g_prep_built; static _Atomic int g_prep_full;
__attribute__((weak)) void dm_prep_progress(int permille) { (void)permille; }   // front_android.c: 0..1000 the panel's bar, -1 done
__attribute__((weak)) int dm_prep_background(void) { return 1; }                 // front_android.c: 1 once the player went on
static void program_build(uint64_t vs, uint64_t fs, uint32_t flip) {   // fs 0: depth only; flip: the integer inputs fetched with the other sign than the shader declares (build_pipeline's vi_flip)
    vkshader_t *stg[3] = {vk_shader(vs, 0), fs ? vk_shader(fs, 1) : NULL, NULL}; if (!stg[0] || (fs && !stg[1]) || stg[0]->xfb) return;
    pkey k; memset(&k, 0, sizeof k); k.key[0] = vs; k.key[1] = fs; k.topo = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; k.mode = 2; k.samples = 1; k.dfmt = VK_FORMAT_D32_SFLOAT; k.dt = k.dw = 1;
    for (uint32_t l = 0; l < 16; l++) if (stg[0]->local[0] >> l & 1)
        k.attr[k.nattr++] = (typeof(k.attr[0])){l, 16, (stg[0]->local[1] | stg[0]->local[2]) >> l & 1 ? (stg[0]->local[1] ^ flip) >> l & 1 ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    if (k.nattr) k.bind[k.nbind++] = (typeof(k.bind[0])){16, 0, 0, 0};
    for (uint32_t i = 0; stg[1] && i < 8; i++) if (stg[1]->out_locs >> i & 1) k.ncol = i + 1;
    for (uint32_t i = 0; i < k.ncol; i++) { k.cfmt[i] = VK_FORMAT_R8G8B8A8_UNORM; k.wmask[i] = 0xf; }
    VkDescriptorSetLayout dsl[5] = {0}; int nsets = 0;
    for (int s = 0; s < 2; s++) if (stg[s]) { dsl[stg[s]->set] = stg[s]->dsl; if (stg[s]->set + 1 > nsets) nsets = stg[s]->set + 1; }
    VkPipeline p = build_pipeline(&k, vk_pipeline_layout(dsl, nsets), stg); if (p != (void *)1) vkDestroyPipeline(V.dev, p, NULL);
}
static void *program_prep_thread(void *arg) {
    int me = (int)(intptr_t)arg, low = 0; pthread_setname_np(pthread_self(), "vk program prep");
    for (;;) {
        if (!low && dm_prep_background()) { low = 1; setpriority(PRIO_PROCESS, 0, 10); if (me >= 3) break; }   // the player went on: three threads, below the game's
        size_t i = __atomic_fetch_add(&g_prep_next, 1, __ATOMIC_RELAXED); if (i >= g_prep_n) break;
        if (!g_prep_full && g_prep_mark[i] != 2) {   // 2: in work when an earlier run stopped
            g_prep_mark[i] = 1; atomic_thread_fence(memory_order_seq_cst); program_build(g_prep[i][0], g_prep[i][1], 0); atomic_thread_fence(memory_order_seq_cst); g_prep_mark[i] = 0; size_t bytes = 0;
            if (++g_prep_built % 128 == 0 && vkGetPipelineCacheData(V.dev, V.pcache, &bytes, NULL) == VK_SUCCESS && bytes > PREP_CACHE_MAX) g_prep_full = 1;
        }
        size_t left = __atomic_sub_fetch(&g_prep_left, 1, __ATOMIC_ACQ_REL);
        dm_prep_progress((int)((g_prep_n - left) * 1000 / g_prep_n));
        if (left) continue;
        VKLOG("programs prepared: %zu of %zu in %.1f s (DM_VK_PROGRAM_PREP)%s; not again with this driver", (size_t)g_prep_built, g_prep_n, (tick() - g_prep_t0) / 1e9, g_prep_full ? ", the cache is full" : "");
        void vk_pipeline_cache_save(void); void vk_prep_note(const uint8_t list[32]); void vk_prep_end(void); vk_pipeline_cache_save(); vk_prep_note(g_prep_hash); vk_prep_end();
        dm_prep_progress(-1);
    }
    return NULL;
}
static void program_prep_start(void) {
    const char *e = getenv("DM_VK_PROGRAM_PREP"), *root = getenv("DM_ROOT"); if (!e || !atoi(e) || !root || !V.pcache || getenv("DM_VK_NOPREWARM")) return;
    char path[1024]; snprintf(path, sizeof path, "%s/vk_programs.bin", root); FILE *f = fopen(path, "rb"); uint32_t h[2] = {0};
    if (!f || fread(h, sizeof h, 1, f) != 1 || h[0] != PROGRAMS_MAGIC || !h[1] || h[1] > 1u << 20 || !(g_prep = malloc((size_t)h[1] * 16)) || fread(g_prep, 16, h[1], f) != h[1]) {
        VKLOG("[RED] DM_VK_PROGRAM_PREP: no whole program list at %s: programs are compiled at their first draw", path); if (f) fclose(f); free(g_prep); g_prep = NULL; return; }
    fclose(f); g_prep_n = g_prep_left = h[1]; CC_SHA256(g_prep, (CC_LONG)(g_prep_n * 16), g_prep_hash);
    int vk_prep_noted(const uint8_t list[32]); if (vk_prep_noted(g_prep_hash)) { VKLOG("programs: all %zu prepared in an earlier run with this driver", g_prep_n); free(g_prep); g_prep = NULL; return; }
    uint8_t *vk_prep_begin(const uint8_t list[32], size_t pairs, size_t *skipped); size_t skipped;
    if (!(g_prep_mark = vk_prep_begin(g_prep_hash, g_prep_n, &skipped))) { LOG("[vk] programs: the preparation did not end in several starts and is left out with this driver: programs are compiled at their first draw"); free(g_prep); g_prep = NULL; return; }
    if (skipped) LOG("[vk] programs: an earlier preparation did not end; %zu programs that were being compiled then are left out", skipped);
    long nc = sysconf(_SC_NPROCESSORS_ONLN); int nt = nc > 1 ? (int)nc : 1; g_prep_t0 = tick(); dm_prep_progress(0);
    VKLOG("programs: preparing %zu on %d threads before play (DM_VK_PROGRAM_PREP)", g_prep_n, nt);
    for (int i = 0; i < nt; i++) { pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED); pthread_create(&t, &a, program_prep_thread, (void *)(intptr_t)i); pthread_attr_destroy(&a); }
}
// ---- programs compiled as soon as the game sets them (DM_VK_PROGRAM_AHEAD=1, a profile's, start-up). A list from the game's files (above) has only the pairs those files
// make: of the 380 that Pokemon Shield drew with up to its first town, 23 were in it, as its models' shaders are paired by the game. But the game sets its programs while a
// place loads, before it draws them. Built one after the other at their first draws into new targets (async_pipe leaves those alone), 652 pipelines held the picture for
// 2.9 and 4.5 s on a Snapdragon 8 Elite, 10.3 s in another run, which looks like a freeze. So each vertex + fragment pair is queued at SetShaders and built by several
// threads into V.pcache (program_build), and the draw's own build then finds its shaders there. A draw that meets a pair in work waits for it; one still queued is built by
// the replay thread itself, while the others go on. No draw is left out. For a game that sets everything at its start it does little (Animal Crossing: about 2,940)
enum { PA_QUEUED = 1, PA_WORK, PA_DONE };   // g_pa_seen's values
typedef struct { uint64_t vs, fs, flip; } pa_pair;   // fs 0: no fragment stage; flip: program_build's
static nvn_hmap g_pa_seen = {.klen = sizeof(pa_pair)}; static pa_pair *g_pa_q; static size_t g_pa_head, g_pa_n, g_pa_cap; static int g_pa_on;
static pthread_mutex_t g_pa_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_pa_cv = PTHREAD_COND_INITIALIZER, g_pa_done_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_pa_built, g_pa_ns, g_pa_taken, g_pa_waits, g_pa_wait_ns;   // under g_pa_mu
static void pa_queue(pa_pair k) {
    pthread_mutex_lock(&g_pa_mu);
    if (!nvn_hm_get(&g_pa_seen, &k)) {
        if (g_pa_n == g_pa_cap) { size_t c = g_pa_cap ? g_pa_cap * 2 : 1024; pa_pair *q = realloc(g_pa_q, c * sizeof *q); if (q) { g_pa_q = q; g_pa_cap = c; } }
        if (g_pa_n < g_pa_cap) { g_pa_q[g_pa_n++] = k; nvn_hm_put(&g_pa_seen, &k, (void *)PA_QUEUED); pthread_cond_signal(&g_pa_cv); }
    }
    pthread_mutex_unlock(&g_pa_mu);
}
static uint32_t pa_flip(const vkshader_t *v, uint32_t loc, VkFormat f) {   // as build_pipeline's vi_flip
    int kind = vertex_integer_kind(f); return ((kind == 2 && (v->local[1] >> loc & 1)) || (kind == 1 && (v->local[2] >> loc & 1))) ? 1u << loc : 0;
}
int vk_shader_stage(uint64_t key);
static void program_set(const uint8_t key[6][8], int n) {   // (the game's thread, in SetShaders)
    if (n != 2) return;
    uint64_t a = key64(key[0]), b = key64(key[1]); int sa = vk_shader_stage(a), sb = vk_shader_stage(b);
    if (sa == 0 && sb == 1) pa_queue((pa_pair){a, b, 0}); else if (sa == 1 && sb == 0) pa_queue((pa_pair){b, a, 0});
}
// Stages the game sets as programs of their own (Pokemon Shield's models: 1 stage each) meet only in a command buffer: the pair is read there when a draw is recorded, a frame
// or so before the replay reaches it, with the sign of its integer inputs, as the other sign is another variant of the shader (its models' bone indices: 17 pairs of 200-350 ms).
// Each recording thread follows the command buffer it writes; one it left and comes back to is followed from its next binds on
typedef struct { uint64_t serial, sh[2]; } pa_prog;   // a program's vertex and fragment shader, 0: has none
typedef struct { uint64_t vs, fs, va; } pa_last;
static __thread struct { const void *cb; uint64_t sh[2]; uint32_t va[16]; int fs_known, other, dirty; pa_prog front[256]; pa_last last[256]; } T_pa;
static void pa_follow(const NVNcommandBuffer *c) {
    if (T_pa.cb != c) { T_pa.cb = c; T_pa.sh[0] = T_pa.sh[1] = 0; T_pa.fs_known = T_pa.other = 0; memset(T_pa.va, 0, sizeof T_pa.va); }
    T_pa.dirty = 1;
}
static void program_bound(const NVNcommandBuffer *c, const prog_t *p, int stages) {
    pa_follow(c);
    int prog_key_known(uint64_t serial, unsigned st, uint8_t key[8]);
    uint32_t mask = stages ? (uint32_t)stages & 0x1f : 0x1f; pa_prog r = {0}; int known = 1; const uint64_t OTHER = ~0ull;
    if (p) {
        pa_prog *f = &T_pa.front[p->serial & 255];
        if (p->serial && f->serial == p->serial) r = *f;
        else {
            known = p->serial && p->nstage <= 6; r.serial = p->serial;
            for (unsigned i = 0; known && i < p->nstage; i++) { uint8_t k[8]; if (!prog_key_known(p->serial, i, k)) { known = 0; break; }
                uint64_t kk = key64(k); int st = vk_shader_stage(kk); if (st == 0 || st == 1) r.sh[st] = kk; else if (st != 5) r.sh[0] = r.sh[1] = OTHER; }   // a geometry or unknown stage
            if (known) *f = r; else r.sh[0] = r.sh[1] = 0;
        }
    }
    if (r.sh[0] == OTHER || r.sh[1] == OTHER) { T_pa.other = 1; r.sh[0] = r.sh[1] = 0; } else if (mask & 4) T_pa.other = 0;
    if (mask & 1 && (r.sh[0] || !r.sh[1])) T_pa.sh[0] = r.sh[0];   // (a fragment-only program keeps the vertex stage: bind_program)
    if (mask & 2) { T_pa.sh[1] = r.sh[1]; T_pa.fs_known = known; }
}
static void program_vattr(const NVNcommandBuffer *c, int n, const uint32_t *st) { pa_follow(c); memset(T_pa.va, 0, sizeof T_pa.va); memcpy(T_pa.va, st, (size_t)n * 4); }   // (n is 16 at most)
static void program_drawn(const NVNcommandBuffer *c) {
    if (!T_pa.dirty || T_pa.cb != c) return;
    T_pa.dirty = 0; if (T_pa.other || !T_pa.sh[0] || !T_pa.fs_known) return;
    pa_last k = {T_pa.sh[0], T_pa.sh[1], 0}; for (int i = 0; i < 16; i++) k.va = (k.va ^ T_pa.va[i]) * 0x9E3779B97F4A7C15ull;
    pa_last *l = &T_pa.last[((k.vs ^ k.fs * 3 ^ k.va) * 0x9E3779B97F4A7C15ull) >> 56]; if (!memcmp(l, &k, sizeof k)) return;
    *l = k; const vkshader_t *v = vk_shader(k.vs, 0); if (!v) return;
    uint32_t flip = 0; for (uint32_t i = 0; i < 16; i++) if ((v->local[1] | v->local[2]) >> i & 1) { va_st a; memcpy(&a, &T_pa.va[i], 4); if (a.fmt) flip |= pa_flip(v, i, vertex_format(a.fmt, 1, v->local[1] >> i & 1)); }
    pa_queue((pa_pair){k.vs, k.fs, flip});
}
static int pa_next(pa_pair *k) {   // the oldest pair still queued (under g_pa_mu); 0: none
    while (g_pa_head < g_pa_n) { *k = g_pa_q[g_pa_head++]; if (nvn_hm_get(&g_pa_seen, k) == (void *)PA_QUEUED) { nvn_hm_put(&g_pa_seen, k, (void *)PA_WORK); return 1; } }
    g_pa_head = g_pa_n = 0; return 0;
}
static void *program_ahead_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk prog ahead"); setpriority(PRIO_PROCESS, 0, 5);
    pthread_mutex_lock(&g_pa_mu);
    for (;;) {
        pa_pair k; while (!pa_next(&k)) pthread_cond_wait(&g_pa_cv, &g_pa_mu);
        pthread_mutex_unlock(&g_pa_mu);
        uint64_t t0 = tick(); program_build(k.vs, k.fs, (uint32_t)k.flip); uint64_t ns = tick() - t0;
        pthread_mutex_lock(&g_pa_mu); nvn_hm_put(&g_pa_seen, &k, (void *)PA_DONE); g_pa_built++; g_pa_ns += ns; pthread_cond_broadcast(&g_pa_done_cv);
        static uint64_t last; if (g_pa_head >= g_pa_n && tick() - last > 5000000000ull) { last = tick();
            VKLOG("programs built ahead so far: %llu in %.0f ms of work; the draws were first for %llu and waited for %llu, %.0f ms (DM_VK_PROGRAM_AHEAD)",
                  (unsigned long long)g_pa_built, g_pa_ns / 1e6, (unsigned long long)g_pa_taken, (unsigned long long)g_pa_waits, g_pa_wait_ns / 1e6); }
    }
    return NULL;
}
void vk_program_ahead_init(void) {   // before the game's first SetShaders (env.txt is read by then)
    extern void (*g_nvn_on_program)(const uint8_t (*)[8], int), (*g_nvn_on_bind)(const NVNcommandBuffer *, const prog_t *, int), (*g_nvn_on_vattr)(const NVNcommandBuffer *, int, const uint32_t *), (*g_nvn_on_draw)(const NVNcommandBuffer *);
    const char *e = getenv("DM_VK_PROGRAM_AHEAD"); if (!e || !atoi(e)) return;
    g_pa_on = 1; g_nvn_on_program = program_set; g_nvn_on_bind = program_bound; g_nvn_on_vattr = program_vattr; g_nvn_on_draw = program_drawn;
}
static void program_ahead_start(void) {   // once V is up
    if (!g_pa_on || !V.pcache) return;
    long nc = sysconf(_SC_NPROCESSORS_ONLN); int nt = nc > 3 ? (int)nc - 2 : 1;
    for (int i = 0; i < nt; i++) { pthread_t t; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED); pthread_create(&t, &a, program_ahead_thread, NULL); pthread_attr_destroy(&a); }
}
static void program_ahead_take(const pkey *key) {   // the replay thread, before it builds a pipeline itself
    if (!g_pa_on || key->key[2]) return;
    const vkshader_t *v = vk_shader(key->key[0], 0); if (!v) return;
    pa_pair k = {key->key[0], key->key[1], 0}; for (uint32_t i = 0; i < key->nattr; i++) k.flip |= pa_flip(v, key->attr[i].loc, (VkFormat)key->attr[i].fmt);
    pthread_mutex_lock(&g_pa_mu); void *st = nvn_hm_get(&g_pa_seen, &k);
    if (st == (void *)PA_QUEUED) { nvn_hm_put(&g_pa_seen, &k, (void *)PA_DONE); g_pa_taken++; }
    else if (st == (void *)PA_WORK) { uint64_t t0 = tick(); g_pa_waits++; while (nvn_hm_get(&g_pa_seen, &k) == (void *)PA_WORK) pthread_cond_wait(&g_pa_done_cv, &g_pa_mu); g_pa_wait_ns += tick() - t0; }
    pthread_mutex_unlock(&g_pa_mu);
}
// ---- what each thread is building, for the crash dump. Issue #64: Super Mario Bros. Wonder crashed in the Adreno 750's shader compiler (libllvm-qgl.so, driver 512.762)
// at its title scene, with no log line to say which pipeline or which thread; and a pipeline that crashes is never recorded for the prewarm, so every run met it again.
// A slot per thread in a build: the crash dump prints each (the crashing thread's marked), with the shaders and the state that pick the driver's compile
enum { NBUILD = 16 };
static struct { _Atomic int tid; volatile int phase; volatile uint64_t ckey; char what[400]; } g_build[NBUILD];   // phase 0: claimed, 1: making shader modules, 2: in the driver's pipeline compile; ckey: the compute shader of a compute pipeline
static int build_begin(void) {   // the slot, or -1 when all are taken (nothing noted)
    int me = gettid(); for (int i = 0; i < NBUILD; i++) { int z = 0; if (atomic_compare_exchange_strong(&g_build[i].tid, &z, me)) { g_build[i].phase = 0; g_build[i].ckey = 0; return i; } }
    return -1;
}
// ---- compute shaders whose pipeline compile crashed the driver (DM_ROOT/vk_compute_crashed.txt, a line "driver version, shader key" each). The crash in issue #64 is in
// the compile of one compute shader of Wonder's bundle (b940aa86d8939c47, agl_technique_pfx: a 16x16x1 group with shared memory), which compute_warm builds a few seconds
// after the first frame whether the game uses it or not: every run ended there. The crash handler writes the line (build_dump, only for the thread that crashed in the
// driver's compile, so an app that is killed during a build lists nothing); from the next start that shader's pipeline is not made ahead, and a dispatch that needs it is
// left out with a [RED] line. A line counts only for the driver version that wrote it, so a driver update tries again. DM_VK_COMPUTE_CRASH_SKIP=0 reads none
enum { NCSKIP = 64 };
static char g_cskip_path[1024]; static uint64_t g_cskip[NCSKIP]; static int g_ncskip;
static void cskip_load(void) {   // once, before compute_warm starts
    const char *root = getenv("DM_ROOT"), *e = getenv("DM_VK_COMPUTE_CRASH_SKIP"); if (!root) return;
    snprintf(g_cskip_path, sizeof g_cskip_path, "%s/vk_compute_crashed.txt", root);
    if (e && !atoi(e)) return;
    FILE *f = fopen(g_cskip_path, "r"); if (!f) return;
    unsigned drv; unsigned long long key;
    while (fscanf(f, "%x %llx", &drv, &key) == 2) {
        int have = drv != V.props.driverVersion; for (int i = 0; i < g_ncskip; i++) have |= g_cskip[i] == key;
        if (!have && g_ncskip < NCSKIP) g_cskip[g_ncskip++] = key;
    }
    fclose(f);
    for (int i = 0; i < g_ncskip; i++) VKLOG("[RED] compute shader %016llx: its pipeline compile crashed this driver (version 0x%x) in an earlier run: not made ahead, and its dispatches are left out (%s)", (unsigned long long)g_cskip[i], V.props.driverVersion, g_cskip_path);
}
static int cskip_has(uint64_t key) { for (int i = 0; i < g_ncskip; i++) if (g_cskip[i] == key) return 1; return 0; }
static void build_end(int i) { if (i >= 0) { g_build[i].phase = 0; atomic_store(&g_build[i].tid, 0); } }
static void build_dump(void) {   // (the crash handler: no locks, no allocation)
    int me = gettid(), n = 0;
    for (int i = 0; i < NBUILD; i++) { int t = atomic_load(&g_build[i].tid); if (!t || !g_build[i].phase) continue; n++;
        char nm[64]; crash_thread_name((unsigned)t, nm, sizeof nm);
        fprintf(stderr, "[dm] [vk] %s thread %#x '%s' was %s: %s\n", t == me ? "this (the crashing)" : "another", (unsigned)t, nm,
                g_build[i].phase == 1 ? "making its shader modules" : "in the driver's pipeline compile", g_build[i].what);
        if (t == me && g_build[i].phase == 2 && g_build[i].ckey && g_cskip_path[0]) {   // (cskip_load reads it at the next start)
            char ln[64]; int k = snprintf(ln, sizeof ln, "%x %016llx\n", V.props.driverVersion, (unsigned long long)g_build[i].ckey);
            int fd = open(g_cskip_path, O_WRONLY | O_CREAT | O_APPEND, 0644); if (fd >= 0) { if (write(fd, ln, (size_t)k) == k) fprintf(stderr, "[dm] [vk] noted in %s: this compute pipeline is not made again on this driver version\n", g_cskip_path); close(fd); } } }
    if (!n) fprintf(stderr, "[dm] [vk] no pipeline was being built\n");
}
static VkPipeline build_pipeline(const pkey *k, VkPipelineLayout layout, vkshader_t *const stg_in[3]) {
    // #404: the Samsung driver crashed compiling a pipeline after reporting no vertex-buffer support for RGB16F.
    // Check the final formats here, after integer remapping and for keys restored by prewarm.
    // DM_VK_SCALED_FETCH=1 (profile, start-up; off by default): a scaled format the device cannot fetch, read by a float input, is fetched as the integer format of its
    // layout and converted in the vertex shader (vk_spv_vertex.h; Adreno 740 has no R8G8B8A8_USCALED, the bone indices of Toy Story 3 Complete Edition's characters,
    // which were all skipped). Vulkan orders each layout UNORM, SNORM, USCALED, SSCALED, UINT, SINT: the integer format is 2 further on. Off, nothing below changes
    static _Atomic int scaled_on = -1; int scaled = atomic_load(&scaled_on);
    if (scaled < 0) { const char *e = getenv("DM_VK_SCALED_FETCH"); scaled = e && atoi(e) > 0; atomic_store(&scaled_on, scaled); }
    // DM_VK_INT_ATTR_FLOAT_FETCH=1 (profile, start-up; off by default): see vertex_format(), which keeps the float fetch of such an input; the variant then bitcasts it (vi_flip bits 48..63)
    static _Atomic int iff_on = -1; int iff = atomic_load(&iff_on);
    if (iff < 0) { const char *e = getenv("DM_VK_INT_ATTR_FLOAT_FETCH"); iff = e && atoi(e) > 0; atomic_store(&iff_on, iff); }
    VkFormat afmt[16]; uint64_t vi_scaled = 0;
    for (uint32_t i = 0; i < k->nattr; i++) {
        VkFormat format = (VkFormat)k->attr[i].fmt; afmt[i] = format;
        VkFormatProperties properties;
        vkGetPhysicalDeviceFormatProperties(V.pd, format, &properties);
        if (!(properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)) {
            int sign = 0; uint32_t l = k->attr[i].loc;
            if (scaled) switch (format) {
            case VK_FORMAT_R8_USCALED: case VK_FORMAT_R8G8_USCALED: case VK_FORMAT_R8G8B8_USCALED: case VK_FORMAT_B8G8R8_USCALED: case VK_FORMAT_R8G8B8A8_USCALED:
            case VK_FORMAT_B8G8R8A8_USCALED: case VK_FORMAT_A8B8G8R8_USCALED_PACK32: case VK_FORMAT_A2R10G10B10_USCALED_PACK32: case VK_FORMAT_A2B10G10R10_USCALED_PACK32:
            case VK_FORMAT_R16_USCALED: case VK_FORMAT_R16G16_USCALED: case VK_FORMAT_R16G16B16_USCALED: case VK_FORMAT_R16G16B16A16_USCALED: sign = 1; break;
            case VK_FORMAT_R8_SSCALED: case VK_FORMAT_R8G8_SSCALED: case VK_FORMAT_R8G8B8_SSCALED: case VK_FORMAT_B8G8R8_SSCALED: case VK_FORMAT_R8G8B8A8_SSCALED:
            case VK_FORMAT_B8G8R8A8_SSCALED: case VK_FORMAT_A8B8G8R8_SSCALED_PACK32: case VK_FORMAT_A2R10G10B10_SSCALED_PACK32: case VK_FORMAT_A2B10G10R10_SSCALED_PACK32:
            case VK_FORMAT_R16_SSCALED: case VK_FORMAT_R16G16_SSCALED: case VK_FORMAT_R16G16B16_SSCALED: case VK_FORMAT_R16G16B16A16_SSCALED: sign = 2; break;
            default: break;
            }
            if (sign && l < 16 && stg_in[0] && !((stg_in[0]->local[1] | stg_in[0]->local[2]) >> l & 1)) {
                VkFormat alt = (VkFormat)(format + 2); vkGetPhysicalDeviceFormatProperties(V.pd, alt, &properties);
                if (properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) { afmt[i] = alt; vi_scaled |= 1ull << (l + (sign == 1 ? 16 : 32)); continue; }
            }
            // Core vertex formats fit here. Prewarm workers can reject the same format concurrently.
            static atomic_uchar noted[256];
            if ((unsigned)format >= sizeof noted / sizeof *noted || !atomic_exchange(&noted[format], 1))
                VKLOG("[RED] graphics pipeline skipped: vertex attribute %u format %d lacks vertex-buffer support (vertex shader %016llx)",
                      k->attr[i].loc, (int)format, (unsigned long long)k->key[0]);
            return (VkPipeline)1;
        }
    }
    // DM_VK_PIPE_LOG: one line per pipeline built, with the state that decides how a material is drawn (shaders, cull/front, depth test/write/func,
    // colour formats, blend). For a game where some materials render wrong and others do not, the lines of the wrong material name the state to compare.
    { static int on = -1; if (on < 0) on = getenv("DM_VK_PIPE_LOG") ? atoi(getenv("DM_VK_PIPE_LOG")) : 0;
      if (on > 0) { static int n; if (n++ < 600)
        VKLOG("pipeline %d: shaders %016llx %016llx %016llx topo %u cull %u front %u mode %u depth test %u write %u func %u stencil %u | colour targets %u (formats %u %u %u %u) depth format %u | samples %u a2c %u blend %u logic %u/%u | attrs %u binds %u",
              n, (unsigned long long)k->key[0], (unsigned long long)k->key[1], (unsigned long long)k->key[2], k->topo, k->cull, k->front, k->mode,
              k->dt, k->dw, k->df, k->st, k->ncol, k->cfmt[0], k->cfmt[1], k->cfmt[2], k->cfmt[3], k->dfmt, k->samples, k->a2c, k->blend_en, k->logic_en, k->logic_op, k->nattr, k->nbind); } }
    VkPipeline p; vkshader_t *stg[3] = {stg_in[0], stg_in[1], stg_in[2] ? vk_shader_gs_topo(stg_in[2], (VkPrimitiveTopology)k->topo) : NULL};
    if (k->gs_split && (k->gs_split > 2 || !stg[2] || !vk_shader_gs_split_ready(stg[2]))) return (VkPipeline)1;
    int bs = build_begin();
    if (bs >= 0) { snprintf(g_build[bs].what, sizeof g_build[bs].what, "graphics pipeline, shaders %016llx %016llx %016llx; topology %u, polygon mode %u, samples %u, "
            "%u colour targets (formats %u %u %u %u), depth format %u; raster discard %u, fragment depth variant %u, dual source %u, transform feedback %d, logic op %u, "
            "vertex attributes %u in %u bindings, integer-texel views %#llx/%#llx %#llx/%#llx, alternative code %u",
            (unsigned long long)k->key[0], (unsigned long long)k->key[1], (unsigned long long)k->key[2], k->topo, k->mode, k->samples, k->ncol, k->cfmt[0], k->cfmt[1], k->cfmt[2], k->cfmt[3],
            k->dfmt, k->raster_discard, k->fdz, k->dual, stg[0] ? stg[0]->xfb : 0, k->logic_en ? k->logic_op : 0, k->nattr, k->nbind,
            (unsigned long long)k->um[0], (unsigned long long)k->im[0], (unsigned long long)k->um[1], (unsigned long long)k->im[1], k->alt); g_build[bs].phase = 1; }
    VkPipelineShaderStageCreateInfo ss[3]; uint32_t ns = 0;
    VkShaderStageFlagBits fl[3] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_GEOMETRY_BIT};
    // the outputs each stage must declare for the next (vk_shader_module): vertex → geometry or fragment, geometry → fragment
    const vkshader_t *fs = stg[1] && !k->raster_discard ? stg[1] : NULL; uint32_t xo[3] = {0};
    if (stg[0]) xo[0] = (stg[2] ? stg[2]->in_locs : fs ? fs->in_locs : 0) & ~stg[0]->out_locs;
    if (stg[2]) xo[2] = (fs ? fs->in_locs : 0) & ~stg[2]->out_locs;
    uint64_t vi_flip = vi_scaled;
    if (stg[0]) for (uint32_t a = 0; a < k->nattr; a++) {
        uint32_t l = k->attr[a].loc; int kind = vertex_integer_kind((VkFormat)k->attr[a].fmt);
        if ((kind == 2 && (stg[0]->local[1] >> l & 1)) || (kind == 1 && (stg[0]->local[2] >> l & 1))) vi_flip |= 1u << l;
        else if (!kind && l < 16 && iff && ((stg[0]->local[1] | stg[0]->local[2]) >> l & 1)) vi_flip |= 1ull << (l + 48);   // float fetch, bitcast to the int input

    }
    // Two bits per colour location: 0 inactive, 1 float/normalized/scaled, 2 uint, 3 sint.
    // Classify the actual Vulkan attachment, including format views, not the texture's base format (opt-in DM_VK_TYPED_COLOR_OUTPUT=1).
    uint32_t colors = 0;
    if (vk_typed_color_output() && fs) for (uint32_t a = 0; a < k->ncol && a < 8; a++) {
        uint32_t cls = 1;
        switch ((VkFormat)k->cfmt[a]) {
        case VK_FORMAT_UNDEFINED: cls = 0; break;
        case VK_FORMAT_R8_UINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8B8_UINT: case VK_FORMAT_B8G8R8_UINT:
        case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_B8G8R8A8_UINT: case VK_FORMAT_A8B8G8R8_UINT_PACK32:
        case VK_FORMAT_R16_UINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16B16_UINT: case VK_FORMAT_R16G16B16A16_UINT:
        case VK_FORMAT_R32_UINT: case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32B32_UINT: case VK_FORMAT_R32G32B32A32_UINT:
        case VK_FORMAT_A2R10G10B10_UINT_PACK32: case VK_FORMAT_A2B10G10R10_UINT_PACK32: cls = 2; break;
        case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8B8_SINT: case VK_FORMAT_B8G8R8_SINT:
        case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_B8G8R8A8_SINT: case VK_FORMAT_A8B8G8R8_SINT_PACK32:
        case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16B16_SINT: case VK_FORMAT_R16G16B16A16_SINT:
        case VK_FORMAT_R32_SINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32_SINT: case VK_FORMAT_R32G32B32A32_SINT:
        case VK_FORMAT_A2R10G10B10_SINT_PACK32: case VK_FORMAT_A2B10G10R10_SINT_PACK32: cls = 3; break;
        default: break;
        }
        colors |= cls << (2 * a);
    }
    for (int i = 0; i < 3; i++) if (stg[i] && !(i == 1 && k->raster_discard)) {
        VkShaderModule mod = i == 2 && k->gs_split ? stg[i]->gs_mod[k->gs_split - 1] :
            vk_shader_module(stg[i], k->um[i], k->im[i], k->alt && !k->um[i] && !k->im[i] && !xo[i] ? 1u << 31 : xo[i], i == 1 ? (k->fdz ? 1 : 0) | (k->dual ? 2 : 0) | (int)k->atest << 2 : 0, i == 0 ? vi_flip : 0, i == 1 ? colors : 0);
        if (i == 0 && vi_scaled && mod == stg[0]->mod) {   // no vertex variant could be made (vk_shader_module fell back to the original): the integer fetch chosen above
            // would feed a float input, which Vulkan leaves undefined. Skip the pipeline, as for a format with no fallback
            static atomic_uchar noted_var; if (!atomic_exchange(&noted_var, 1))
                VKLOG("[RED] graphics pipeline skipped: no vertex shader variant for the scaled attributes %#llx (vertex shader %016llx)", (unsigned long long)vi_scaled, (unsigned long long)k->key[0]);
            return (VkPipeline)1;
        }
        ss[ns++] = (VkPipelineShaderStageCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, vk_sg_pin(fl[i], NULL), 0, fl[i], mod, "main", NULL};   // (pNext: DM_VK_SUBGROUP_PIN)
    }
    int flat = (int)k->debug_mode;
    if (!fs) flat = 0;
    if (flat & 1) {   // DM_VK_X_FLAT_VS: the fragment stage becomes flatdbg.frag
        static VkShaderModule fm; if (!fm) { VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof flatdbg_frag_spv, flatdbg_frag_spv}; VKCHK(vkCreateShaderModule(V.dev, &mi, NULL, &fm)); }
        for (uint32_t i = 0; i < ns; i++) if (ss[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) ss[i].module = fm;
    }
    if (flat) { static int n; if (n++ < 12) VKLOG("debugging: vertex shader %016llx with fragment %016llx: mode %d (1 magenta, 2 no depth test, 4 no blending); %u colour targets, blending %#x (target 0: src %u dst %u op %u, alpha src %u dst %u op %u, write mask %#x), depth test %u write %u func %u",
        (unsigned long long)stg[0]->key, (unsigned long long)fs->key, flat, k->ncol, k->blend_en, k->bl[0].src, k->bl[0].dst, k->bl[0].eq, k->bl[0].srca, k->bl[0].dsta, k->bl[0].eqa, k->wmask[0], k->dt, k->dw, k->df); }
    VkVertexInputAttributeDescription ad[16]; VkVertexInputBindingDescription bd[17]; VkVertexInputBindingDivisorDescriptionEXT dd[17]; uint32_t ndd = 0;
    for (uint32_t i = 0; i < k->nattr; i++) ad[i] = (VkVertexInputAttributeDescription){k->attr[i].loc, k->attr[i].binding, afmt[i], k->attr[i].off};
    for (uint32_t i = 0; i < k->nbind; i++) { bd[i] = (VkVertexInputBindingDescription){k->bind[i].binding, k->bind[i].stride, (VkVertexInputRate)k->bind[i].rate};
        if (k->bind[i].rate && k->bind[i].divisor > 1) {
            if (V.has_divisor) dd[ndd++] = (VkVertexInputBindingDivisorDescriptionEXT){k->bind[i].binding, k->bind[i].divisor};
            else VKRED_ONCE(176, "vertex stream stepping per %u instances on a device without vertexAttributeInstanceRateDivisor: read per instance", k->bind[i].divisor); } }
    VkPipelineVertexInputDivisorStateCreateInfoEXT dvs = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_DIVISOR_STATE_CREATE_INFO_EXT, NULL, ndd, dd};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, ndd ? &dvs : NULL, 0, k->nbind, bd, k->nattr, ad};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, (VkPrimitiveTopology)k->topo, k->restart};
    VkPipelineViewportDepthClipControlCreateInfoEXT dcc = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT, NULL, k->clip_neg1};
    VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, k->clip_neg1 && V.has_depth_clip_ctl ? &dcc : NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, k->depth_clamp, k->raster_discard,
        k->mode == 0 ? VK_POLYGON_MODE_POINT : k->mode == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL, k->cull, k->front ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE,
        k->bias_en, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, (VkSampleCountFlagBits)k->samples, 0, 0, NULL, k->a2c, 0};
    if (flat & 8) ms.alphaToCoverageEnable = 0;
    if (flat & 16) rs.depthBiasEnable = 0;
    VkStencilOpState sf = {sop(k->sfail[0]), sop(k->szpass[0]), sop(k->szfail[0]), cmpop(k->sf[0]), 0xff, 0xff, 0}, sb = {sop(k->sfail[1]), sop(k->szpass[1]), sop(k->szfail[1]), cmpop(k->sf[1]), 0xff, 0xff, 0};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, NULL, 0, k->dt, k->dt && k->dw, cmpop(k->df), 0, k->st, sf, sb, 0, 1};
    if (flat & 2) { ds.depthTestEnable = ds.depthWriteEnable = ds.stencilTestEnable = 0; }
    if (flat & 32) ds.depthTestEnable = ds.depthWriteEnable = 0;
    if (flat & 64) ds.stencilTestEnable = 0;
    VkPipelineColorBlendAttachmentState cba[8];
    for (uint32_t i = 0; i < k->ncol; i++) cba[i] = (VkPipelineColorBlendAttachmentState){(k->blend_en >> i) & 1, bfac(k->bl[i].src), bfac(k->bl[i].dst), bop(k->bl[i].eq),
        bfac(k->bl[i].srca), bfac(k->bl[i].dsta), bop(k->bl[i].eqa), k->wmask[i]};
    if (flat & 4) for (uint32_t i = 0; i < k->ncol; i++) { cba[i].blendEnable = 0; cba[i].colorWriteMask = 0xf; }
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, k->logic_en, (VkLogicOp)k->logic_op, k->ncol, cba, {0, 0, 0, 0}};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                            VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_LINE_WIDTH};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, sizeof dyn / sizeof *dyn, dyn};
    VkFormat cf[8]; for (uint32_t i = 0; i < k->ncol; i++) cf[i] = (VkFormat)k->cfmt[i];
    VkFormat df = (VkFormat)k->dfmt;
    int has_stencil = df == VK_FORMAT_D24_UNORM_S8_UINT || df == VK_FORMAT_D32_SFLOAT_S8_UINT || df == VK_FORMAT_S8_UINT;
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, k->ncol, cf, df == VK_FORMAT_S8_UINT ? VK_FORMAT_UNDEFINED : df, has_stencil ? df : VK_FORMAT_UNDEFINED};
    VkRenderPass prp = rp_on() ? rp_compat(k->ncol, k->cfmt, k->dfmt, k->samples) : VK_NULL_HANDLE;   // with render passes, pipelines are made against a compatible one
    if (!prp && !V.has_dynrender) { build_end(bs); return (VkPipeline)1; }   // no compatible render pass and no dynamic rendering: no valid pipeline (pass_commit skips such passes)
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, prp ? NULL : &rci, 0, ns, ss, &vi, &ia, NULL, &vs, &rs, &ms, &ds, &cb, &dy, layout, prp, 0, VK_NULL_HANDLE, -1};
    if (bs >= 0) g_build[bs].phase = 2;
    VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &p);
    vk_pipeline_cache_changed();
    build_end(bs);
    static uint64_t n; uint64_t c = __atomic_add_fetch(&n, 1, __ATOMIC_RELAXED);
    if (r) { LOG("[RED] [vk] graphics pipeline failed (%d): shaders %016llx %016llx %016llx", r, (unsigned long long)k->key[0], (unsigned long long)k->key[1], (unsigned long long)k->key[2]); p = (VkPipeline)1; }
    else if (c % 200 == 0) VKLOG("%llu graphics pipelines", (unsigned long long)c);
    __atomic_add_fetch(&g_vkst.pipes_built, 1, __ATOMIC_RELAXED);
    return p;   // (VkPipeline)1 = failed
}

