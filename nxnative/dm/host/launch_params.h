// The launch parameter of a program that its application's launcher (program 0) starts with oe::ExecuteProgram: the choices the launcher would offer, from DM_LAUNCH_PARAMS ("-R|-O"), the first
// one by default. The choice is a line of text in <app folder>/launch_param.txt, so it holds from start to start. Pure text here, for tests/test_launch_params.py; the callers are in hle_oe.c.
#pragma once
#include <string.h>
#define LAUNCH_PARAM_MAX 128
// entry i of the list into out (LAUNCH_PARAM_MAX); 0 past its end
static int launch_param_at(const char *list, int i, char *out) {
    const char *p = list;
    for (; i > 0; i--) { p = strchr(p, '|'); if (!p) return 0; p++; }
    size_t n = strcspn(p, "|"); if (n >= LAUNCH_PARAM_MAX) n = LAUNCH_PARAM_MAX - 1;
    memcpy(out, p, n); out[n] = 0; return 1;
}
// the index of the saved choice in the list; 0 (the first) when there is none or the list no longer has it
static int launch_param_index(const char *list, const char *saved) {
    char t[LAUNCH_PARAM_MAX];
    if (saved && *saved) for (int i = 0; launch_param_at(list, i, t); i++) if (!strcmp(t, saved)) return i;
    return 0;
}
static int launch_param_next(const char *list, int i) { char t[LAUNCH_PARAM_MAX]; return launch_param_at(list, i + 1, t) ? i + 1 : 0; }
