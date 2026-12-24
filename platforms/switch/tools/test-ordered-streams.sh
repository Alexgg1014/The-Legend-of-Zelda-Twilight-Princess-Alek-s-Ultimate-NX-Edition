#!/usr/bin/env bash
# aleks2 (1.2.2): builds and runs ordered_streams_test.cpp against Aurora's real ordered path (extern/aurora/lib/gfx/ordered.cpp)
# and its real FIFO (lib/gx/fifo.cpp) with the g++ on PATH, under ThreadSanitizer when the compiler has it (SANITIZE=0: off).
# Headers come from a configured build's _deps: DEPS=<dir> to choose (needs fmt-src, dawn-src and dawn-build/gen).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${TMPDIR:-/tmp}/dusk-ordered-streams"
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
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=thread - -o /dev/null 2>/dev/null; then
  flags+=(-fsanitize=thread)
fi
# The bounds assert of process_to, as in test-fifo-double-buffer.sh.
echo 'race:aurora::gx::fifo::detail::sBufferSize' > tsan.supp
g++ "${flags[@]}" "$root/extern/aurora/lib/gx/fifo.cpp" "$root/extern/aurora/lib/gfx/ordered.cpp" \
  "$here/ordered_streams_test.cpp" -o ordered_streams_test
TSAN_OPTIONS="suppressions=$out/tsan.supp ${TSAN_OPTIONS:-}" ./ordered_streams_test
