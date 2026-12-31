// Linked into every test: what dm.h's LOG and the audio sink call in host files a unit test leaves out. Weak, so a test that includes the real file uses that
double __attribute__((weak)) dm_log_elapsed(void) { return 0; }            // main.c
int __attribute__((weak)) dm_thread_in_background(void) { return 0; }      // hle_thread.c
