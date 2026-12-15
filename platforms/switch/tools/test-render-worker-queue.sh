#!/usr/bin/env bash
# aleks2 (720p60 step 15): builds and runs render_worker_queue_test.cpp against Aurora's real render worker queue
# (extern/aurora/lib/gfx/render_worker.cpp; lib/thread.cpp needs SDL, so the test defines what the queue code links to) with the g++ on PATH, under ThreadSanitizer when the
# compiler has it (SANITIZE=0 turns it off).
# fmt comes from a configured build's _deps (FMT_INCLUDE=<dir> to choose); Tracy's macros are stubbed (no profiling).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${TMPDIR:-/tmp}/dusk-render-worker-queue"
mkdir -p "$out/stub/tracy"
cd "$out"
fmt_inc="${FMT_INCLUDE:-}"
if [ -z "$fmt_inc" ]; then
  for d in "$root"/build/*/_deps/fmt-src/include; do
    [ -f "$d/fmt/format.h" ] && fmt_inc="$d" && break
  done
fi
if [ -z "$fmt_inc" ] || [ ! -f "$fmt_inc/fmt/format.h" ]; then
  echo "no fmt headers: configure a build first or set FMT_INCLUDE" >&2
  exit 1
fi
cat > stub/tracy/Tracy.hpp <<'EOF'
#pragma once
#define ZoneScoped
#define ZoneScopedN(name)
#define TracyPlot(name, value)
#define FrameMark
EOF
flags=(-std=c++20 -O1 -g -pthread -DFMT_HEADER_ONLY -DTARGET_PC
       -I"$out/stub" -I"$fmt_inc" -I"$root/extern/aurora/include" -I"$root/extern/aurora/lib")
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=thread - -o /dev/null 2>/dev/null; then
  flags+=(-fsanitize=thread)
fi
g++ "${flags[@]}" "$root/extern/aurora/lib/gfx/render_worker.cpp"   "$here/render_worker_queue_test.cpp" -o render_worker_queue_test
./render_worker_queue_test
