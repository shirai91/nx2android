// nn::web::OfflineWebSession: an HTML page of the game's own document, shown by the web applet over the running game, which drives it with content messages. Super Mario 3D All-Stars'
// games start their launcher's pause menu this way at boot, hidden, and let it appear on Minus. The SDK's own Start creates a library applet (null read in StartLibraryAppletImmediately).
// No front end here shows a page, so a stand-in answers, as nxnative's does without a web view: the page loads at once and sends one empty content message (the game waits for any
// before Appear), and it closes as soon as it appears (exit reason 0, no last URL), so the game goes on where it was.
// OfflineHtmlPageReturnValue: u64 exit reason at +0, the last URL at +8 (0x1000 bytes), its size at +0x1008
// Adapted from seedds/nxnative 78b114e6 (dm/host/hle_web.c, its stand-in without a web view) under the MIT licence.
#include "hle.h"

enum { WEB_NONE, WEB_STARTED, WEB_ENDED };
static _Alignas(16) uint8_t g_ev_web[0x100];   // the exit event the game waits on
static pthread_mutex_t g_web_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_web_cv = PTHREAD_COND_INITIALIZER;
static int g_web_state, g_web_ready, g_web_reason;   // g_web_ready: the ready message is not taken yet

static void web_end(int reason) {
    pthread_mutex_lock(&g_web_mu);
    int was = g_web_state;
    // the exit event inside the lock: signaled after it, it could land on a session another thread started in between
    if (was == WEB_STARTED) { g_web_state = WEB_ENDED; g_web_reason = reason; hle_signal_system_event(g_ev_web); pthread_cond_broadcast(&g_web_cv); }
    pthread_mutex_unlock(&g_web_mu);
}

HLE_FORCE("_ZN2nn3web17OfflineWebSessionC1Ev", "offline HTML session: no applet, nothing to construct", void, h_webs_Ctor, void *s) { (void)s; }
HLE_FORCE("_ZN2nn3web17OfflineWebSessionD1Ev", "offline HTML session: nothing to destroy", void, h_webs_Dtor, void *s) { (void)s; }
HLE_FORCE("_ZN2nn3web17OfflineWebSession17GetWorkBufferSizeEv", "offline HTML session: the SDK's work buffer size (0xd0), unused by the host", size_t, h_webs_WorkSize, void) { return 0xd0; }
HLE_FORCE("_ZN2nn3web17OfflineWebSession10InitializeEPvm", "offline HTML session: the work buffer is not used", void, h_webs_Init, void *s, void *buf, size_t n) { (void)s; (void)buf; (void)n; }
HLE_FORCE("_ZN2nn3web17OfflineWebSession8FinalizeEv", "offline HTML session: a page still open is closed", void, h_webs_Fini, void *s) {
    (void)s; web_end(2); pthread_mutex_lock(&g_web_mu); g_web_state = WEB_NONE; g_web_ready = 0; pthread_mutex_unlock(&g_web_mu); }
HLE_FORCE("_ZN2nn3web17OfflineWebSession5StartEPPNS_2os15SystemEventTypeERKNS0_22ShowOfflineHtmlPageArgE", "start an offline HTML page (no web applet: a stand-in without a picture)",
          Result, h_webs_Start, void *s, void **ev, const void *arg) {
    (void)s; (void)arg;
    pthread_mutex_lock(&g_web_mu);
    hle_bind_system_event(g_ev_web, 0); hle_clear_system_event(g_ev_web);
    if (ev) *ev = g_ev_web;
    g_web_state = WEB_STARTED; g_web_ready = 1; g_web_reason = 0; pthread_mutex_unlock(&g_web_mu);
    static int n; if (n++ < 8) LOG("web::OfflineWebSession::Start: no page is shown; the stand-in is ready at once and closes when it appears");
    return RES_OK;
}
HLE_FORCE("_ZN2nn3web17OfflineWebSession6AppearEv", "show the offline HTML page: the stand-in closes at once", unsigned, h_webs_Appear, void *s) {
    (void)s; static int n; if (n++ < 8) LOG("web::OfflineWebSession::Appear: the stand-in closes at once");
    web_end(0); return 1; }
HLE_FORCE("_ZN2nn3web17OfflineWebSession21TrySendContentMessageEPKcm", "content message to the offline HTML page: taken, nobody reads it", unsigned, h_webs_Send, void *s, const char *msg, size_t n) {
    (void)s; (void)msg; (void)n; return 1; }
HLE_FORCE("_ZN2nn3web17OfflineWebSession24TryReceiveContentMessageEPmPcm", "content message from the offline HTML page: the stand-in's empty ready message, once", unsigned, h_webs_Recv,
          void *s, size_t *out, char *buf, size_t n) {
    (void)s;
    pthread_mutex_lock(&g_web_mu); int got = g_web_ready; g_web_ready = 0; pthread_mutex_unlock(&g_web_mu);
    if (got) { if (buf && n) buf[0] = 0; if (out) *out = 0; }
    return (unsigned)got;
}
HLE_FORCE("_ZNK2nn3web17OfflineWebSession16NeedsWaitForExitEv", "whether the offline HTML page was started and not waited for", unsigned, h_webs_Needs, const void *s) {
    (void)s; pthread_mutex_lock(&g_web_mu); int r = g_web_state != WEB_NONE; pthread_mutex_unlock(&g_web_mu); return (unsigned)r; }
HLE_FORCE("_ZN2nn3web17OfflineWebSession11RequestExitEv", "close the offline HTML page at the game's request (exit reason 2)", void, h_webs_ReqExit, void *s) { (void)s; web_end(2); }
HLE_FORCE("_ZN2nn3web17OfflineWebSession11WaitForExitEPNS0_26OfflineHtmlPageReturnValueE", "wait for the offline HTML page's end: its exit reason, no last URL", Result, h_webs_Wait, void *s, uint8_t *rv) {
    (void)s;
    pthread_mutex_lock(&g_web_mu);
    while (g_web_state == WEB_STARTED) pthread_cond_wait(&g_web_cv, &g_web_mu);
    if (rv) { uint64_t r = (uint64_t)g_web_reason, z = 0; memcpy(rv, &r, 8); rv[8] = 0; memcpy(rv + 0x1008, &z, 8); }
    g_web_state = WEB_NONE; g_web_ready = 0;
    hle_clear_system_event(g_ev_web);
    pthread_mutex_unlock(&g_web_mu);
    return RES_OK;
}
