#!/usr/bin/env bash
# aleks2 (replay phase 1): builds and runs replay_probe_test.cpp against the real extern/aurora/lib/gx/replay_probe.cpp and fifo.cpp
# with the g++ on PATH, under ASan/UBSan when the compiler has them (SANITIZE=0: off).
# Headers come from a configured build's _deps: DEPS=<dir> to choose (needs fmt-src, dawn-src and dawn-build/gen).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${TMPDIR:-/tmp}/dusk-replay-probe"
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
cd "$out"
cat > stub/tracy/Tracy.hpp <<'EOT'
#pragma once
#define ZoneScoped
#define ZoneScopedN(name)
#define TracyPlot(name, value)
#define FrameMark
EOT
flags=(-std=c++20 -O1 -g -pthread -DFMT_HEADER_ONLY -DTARGET_PC -DAURORA_GFX_DEKO3D=1 -DWEBGPU_DAWN
       -I"$out/stub" -I"$deps/fmt-src/include" -I"$deps/dawn-src/include" -I"$deps/dawn-build/gen/include"
       -I"$deps/dawn-src/third_party/abseil-cpp" -I"$deps/xxhash-src"
       -I"$root/extern/aurora/include" -I"$root/extern/aurora/lib" -I"$root/extern/aurora/lib/deko")
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=address,undefined - -o /dev/null 2>/dev/null; then
  flags+=(-fsanitize=address,undefined)
fi
g++ "${flags[@]}" "$root/extern/aurora/lib/gx/fifo.cpp" "$root/extern/aurora/lib/gx/replay_probe.cpp" \
  "$here/replay_probe_test.cpp" -o replay_probe_test
./replay_probe_test
