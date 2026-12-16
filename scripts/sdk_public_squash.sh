#!/bin/sh
# Make the public history of our ps3recomp fork: upstream's history as it is, then our changes as a
# few commits by area (not our 200+ working commits, whose messages name lifted functions and test
# runs). Uses a temporary index, so the SDK's working tree and branch are not touched.
#
#   scripts/sdk_public_squash.sh <upstream base> <our tip> <new branch> "<author name>" <author email>
#
# Every area's files are taken whole from <our tip>. Run scripts/leakscan.py on the result before
# any push.
set -e
BASE="$1"; TIP="$2"; BR="$3"; AN="$4"; AE="$5"
cd "$(dirname "$0")/../ps3recomp"
export GIT_INDEX_FILE="$(git rev-parse --git-dir)/index.public-squash"
rm -f "$GIT_INDEX_FILE"
git read-tree "$BASE"
parent="$BASE"
commit_area() {
    msg="$1"; shift
    git ls-tree -r "$TIP" -- "$@" | git update-index --index-info
    tree=$(git write-tree)
    if [ "$tree" = "$(git rev-parse "$parent^{tree}")" ]; then return; fi
    parent=$(printf '%s\n\nCo-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n' "$msg" |
        GIT_AUTHOR_NAME="$AN" GIT_AUTHOR_EMAIL="$AE" GIT_COMMITTER_NAME="$AN" GIT_COMMITTER_EMAIL="$AE" \
        git commit-tree "$tree" -p "$parent")
    echo "$parent $msg" | head -1
}
commit_area "SPU runtime: native SPURS job manager, task pool, float modes, DMA and channel fast paths

Work done while bringing up Heavenly Sword: the WWS job manager run natively, SPURS task threads
pooled, the SPU's round-toward-zero floats on the host where exact, lean channel/DMA paths." \
    runtime/spu libs/spurs
commit_area "RSX: Vulkan backend, shared draw engine, fragment program decompiler fixes

The Vulkan renderer and the draw engine it shares with D3D12, vertex compaction and caching,
FIFO walker fast path, fragment program condition codes, render-target tables." \
    libs/video
commit_area "PPU runtime, syscalls and memory: lean dispatch, sync primitives, guest memory

Indirect-call and TLS fast paths, lwmutex/cond/event queue behaviour checked against the game,
guest memory views and superpages, host thread placement." \
    runtime/ppu runtime/syscalls runtime/memory runtime/host libs/sync include
commit_area "PS5 platform layer (homebrew, payload SDK)" runtime/platform
commit_area "HLE libraries: DualSense input with motion, audio, filesystem, network, system utility" \
    libs/input libs/audio libs/filesystem libs/network libs/system
commit_area "Tools, tests and build: lifter fixes, job-module lifter, build options" \
    tools tests cmake CMakeLists.txt
left=$(git diff --name-only "$parent" "$TIP" | wc -l)
rm -f "$GIT_INDEX_FILE"
git branch -f "$BR" "$parent"
echo "branch $BR = $parent; files still different from $TIP: $left"
