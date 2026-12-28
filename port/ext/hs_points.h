#pragma once
/* A place in the game's code that an optional feature needs (geometry in place, the later wait). scripts/version_port.py turns the address into
 * another edition's; where it cannot, HS_PT(...) becomes an odd number, which no address is, and the feature is refused: scripts/guard_points.py
 * checks every point against the edition's own code and writes hs_guard_points.cpp beside the lifted code with the two answers below. */
#define HS_PT(a) (a)
#ifdef __cplusplus
extern "C" {
#endif
extern const int hs_geo_points, hs_late_points;      /* 1: every point of the feature was found and checked */
extern const char hs_guard_points_note[];            /* why not */
#ifdef __cplusplus
}
#endif
