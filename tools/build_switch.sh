#!/usr/bin/env bash
set -euo pipefail

: "${DEVKITPRO:?Set DEVKITPRO to the devkitPro installation}"
source_root="${1:-$(pwd)}"
build_root="${2:-${source_root}/build/switch}"
toolchain="${DEVKITPRO}/cmake/Switch.cmake"
dist_root="${3:-${source_root}/dist/StarFoxEnhanced-switch}"

cmake -S "${source_root}" -B "${build_root}" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="${toolchain}" \
    -DSWITCH=ON \
    -DCMAKE_BUILD_TYPE=Release \
    -DSTARFOX_BUILD_TESTS=OFF \
    -DSTARFOX_BUILD_RUNTIME=ON \
    -DSTARFOX_PACKAGE_MSU1_MUSIC=OFF
cmake --build "${build_root}" --target starfox_pc
cmake --build "${build_root}" --target starfox_pc_nro

python3 "${source_root}/tools/stage_switch_package.py" \
    --source-root "${source_root}" --nro "${build_root}/StarFoxEnhanced.nro" \
    --destination "${dist_root}"
