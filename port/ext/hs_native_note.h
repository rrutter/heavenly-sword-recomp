#pragma once
/* One line at the start of the log: which edition's code this is, whether native main runs, and whether the guards of the later wait and of geometry in
 * place found their places. The release builder writes hs_native_note.cpp beside the lifted code (builder/hsbuild/pipeline.py), scripts/guard_points.py
 * writes hs_guard_points.cpp. A lifted folder made by hand has no note: the line then says so. */
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
extern const char hs_guard_counts[];
#ifndef HS_NO_NATIVE_NOTE
extern const char hs_native_edition[], hs_native_note[]; extern const unsigned hs_native_want;
#endif
#ifdef __cplusplus
}
#endif
static inline void hs_native_say(int on, unsigned have, const char* off)
{
#ifdef HS_NO_NATIVE_NOTE
    const char *ed = "lab folder", *note = "no list compared"; const unsigned want = have; const int left_out = !on && !*off;
#else
    const char *ed = hs_native_edition, *note = hs_native_note; const unsigned want = hs_native_want; const int left_out = !want;      /* 0: the builder left it out, the note says why */
#endif
    if (on && have == want) fprintf(stderr, "[native] %s: native main ON, %u of %u, %s; %s\n", ed, have, want, note, hs_guard_counts);
    else if (on) fprintf(stderr, "[native] %s: native main ON, but %u functions where the list says %u; %s\n", ed, have, want, hs_guard_counts);
    else fprintf(stderr, "[native] %s: native main OFF: %s; %s\n", ed, left_out ? note : off, hs_guard_counts);
}
