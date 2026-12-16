#!/usr/bin/env bash
# Make ~/ps5-rpcs3/HS_RecompTitle from the PS5_RPCS3Title template (once):
# the template's sources copied (no build/, dist/, .git, no RPCS3), its .deps
# linked, and HS-clean/ps5title/ (our hs.cmake, title_main.cpp, param.json)
# laid over it. Re-running refreshes only our overlay.
set -euo pipefail
SRC=$HOME/ps5-rpcs3/PS5_RPCS3Title
DST=$HOME/ps5-rpcs3/HS_RecompTitle
HSREPO="$(cd "$(dirname "$0")/../.." && pwd)"
OVL=$HSREPO/ps5title
if [[ ! -d $DST ]]; then
    mkdir -p "$DST"
    (cd "$SRC" && tar --exclude=./build --exclude=./dist --exclude=./.git --exclude=./.deps \
        --exclude=./rpcs3 -cf - .) | (cd "$DST" && tar -xf -)
    ln -s "$SRC/.deps" "$DST/.deps"
    echo "created $DST"
fi
mkdir -p "$DST/hs"
cp "$OVL/hs.cmake" "$OVL/title_main.cpp" "$DST/hs/"
cp "$OVL"/hs_*.h "$DST/hs/"        # hs_lineup.h (the flight list), hs_tls_fast.h
cp "$OVL/param.json" "$DST/ps5/sce_sys/param.json"
# where this repo and the port build are, for hs.cmake
printf 'set(HS_REPO "%s")\nset(HS_PS5_BUILD "%s")\n' "$HSREPO" "$HOME/hs-ps5" > "$DST/hs/hs_paths.cmake"
# the title's program is ours: include hs/hs.cmake where the template took rpcs3/rpcs3.cmake
if ! grep -q 'hs/hs.cmake' "$DST/ps5/CMakeLists.txt"; then
    sed -i 's|if(EXISTS ${ROOT}/rpcs3/rpcs3.cmake AND NOT PS5_HOST_REFERENCE)|if(EXISTS ${ROOT}/hs/hs.cmake AND NOT PS5_HOST_REFERENCE)\n\tinclude(${ROOT}/hs/hs.cmake)\nelseif(EXISTS ${ROOT}/rpcs3/rpcs3.cmake AND NOT PS5_HOST_REFERENCE)|' "$DST/ps5/CMakeLists.txt"
fi
grep -n 'hs/hs.cmake\|rpcs3/rpcs3.cmake' "$DST/ps5/CMakeLists.txt"
echo overlay-ok
