// the loader's module table (loader.c), which crash.c's report walks: the unit test has no modules
#include "../dm.h"
static module_t g_mod_slots[128]; module_t *g_mod = g_mod_slots;
int g_nmod;
module_t *module_of(const void *p) { (void)p; return 0; }
