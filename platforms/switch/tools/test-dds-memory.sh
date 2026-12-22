#!/usr/bin/env bash
# aleks2 (1.2.2, issue 22): builds and runs dds_memory_test.cpp against Aurora's real DDS loader (extern/aurora/lib/gfx/
# dds_io.cpp, texture_format.cpp) with the g++ on PATH.
# Headers come from a configured build's _deps: DEPS=<dir> to choose (needs fmt-src, sdl-src, dawn-src and dawn-build/gen).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${TMPDIR:-/tmp}/dusk-dds-memory"
mkdir -p "$out/stub/tracy"
deps="${DEPS:-}"
if [ -z "$deps" ]; then
  for d in "$root"/build/*/_deps; do
    [ -f "$d/dawn-build/gen/include/dawn/webgpu_cpp.h" ] && deps="$d" && break
  done
fi
if [ -z "$deps" ] || [ ! -f "$deps/fmt-src/include/fmt/format.h" ]; then
  echo "no fmt/dawn headers: configure a build first or set DEPS" >&2
  exit 1
fi
: > "$out/stub/tracy/Tracy.hpp"
flags=(-std=c++20 -O1 -g -pthread -DFMT_HEADER_ONLY -DTARGET_PC -DWEBGPU_DAWN -ffunction-sections -Wl,--gc-sections
       -Wl,--wrap=calloc -Wl,--wrap=malloc
       -I"$out/stub" -I"$deps/fmt-src/include" -I"$deps/sdl-src/include" -I"$deps/dawn-src/include"
       -I"$deps/dawn-build/gen/include" -I"$deps/dawn-src/third_party/abseil-cpp" -I"$deps/xxhash-src"
       -I"$root/extern/aurora/include" -I"$root/extern/aurora/lib")
g++ "${flags[@]}" "$root/extern/aurora/lib/gfx/dds_io.cpp" "$root/extern/aurora/lib/gfx/texture_format.cpp" \
  "$here/dds_memory_test.cpp" -o "$out/dds_memory_test"
"$out/dds_memory_test"
