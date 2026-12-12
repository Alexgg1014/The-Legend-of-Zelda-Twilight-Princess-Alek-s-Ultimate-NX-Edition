#!/usr/bin/env python3
"""aleks2 (V1-rc12): symbolize a profile written by src/dusk/sampler.cpp (perf-lab profile_main = 1; with
profile_fifo = 1 the GX FIFO worker too, one report per thread).

    profile_report.py PROFILE (--elf dusklight.elf [--nm aarch64-none-elf-nm] | --symbols nm.txt) [--top 40]
                      [--phase t]

720p60 step 3: sampler v3 tags every sample with the main loop's phase (b between frames, s frame start, n normal,
i interpolated only, t with a sim tick). Each thread's report starts with the share of each phase; --phase keeps only
the samples of the given phases (e.g. --phase t for the frames with a simulation tick, --phase it for both kinds).

The profile's header gives the NRO base; every address is made relative to it and looked up in the ELF's symbol table
(nm -C -n --defined-only: the ELF is linked at 0, like the NRO's first byte). Prints:
  * self: the function the PC was in (where the time is spent);
  * inclusive: every function on the sampled chain (PC, LR, two frame records), once per sample;
  * stacks: function(PC) <- caller <- caller's caller.
Addresses outside the NRO (mods' code, the kernel) are counted as [outside NRO].
"""
import argparse
import bisect
import collections
import re
import subprocess
import sys

OUTSIDE = "[outside NRO]"


def read_symbols(lines):
    """nm -C -n output -> sorted (addresses, names) of code symbols."""
    addrs, names = [], []
    for line in lines:
        parts = line.rstrip("\n").split(" ", 2)
        if len(parts) < 3 or parts[1] not in ("T", "t", "W", "w"):
            continue
        try:
            addr = int(parts[0], 16)
        except ValueError:
            continue
        addrs.append(addr)
        names.append(parts[2])
    order = sorted(range(len(addrs)), key=lambda i: addrs[i])
    return [addrs[i] for i in order], [names[i] for i in order]


THREAD_NAMES = {"m": "main thread", "f": "GX FIFO worker"}
PHASE_NAMES = {"b": "between frames", "s": "frame start", "n": "normal frame", "i": "interpolated only",
               "t": "with a sim tick", "?": "untagged"}


def read_phased(lines):
    """Samples as (thread, phase, (pc, lr, f1, f2)). v1 lines are 'pc lr f1 f2' (main thread), v2 lines start with a
    thread tag (m, f), v3 lines (720p60 step 3) with a thread tag and a phase tag. No phase tag reads as '?'."""
    base, samples = None, []
    for line in lines:
        if line.startswith("#"):
            m = re.search(r"NRO base 0x([0-9a-fA-F]+)", line)
            if m:
                base = int(m.group(1), 16)
            continue
        parts = line.split()
        tag, phase = "m", "?"
        if len(parts) == 6:
            tag, phase, parts = parts[0], parts[1], parts[2:]
        elif len(parts) == 5:
            tag, parts = parts[0], parts[1:]
        if len(parts) != 4:
            continue
        try:
            samples.append((tag, phase, tuple(int(p, 16) for p in parts)))
        except ValueError:
            continue
    if base is None:
        raise SystemExit("no 'NRO base' in the profile header")
    return base, samples


def read_tagged(lines):
    """Samples as (thread, (pc, lr, f1, f2)), any sampler version."""
    base, phased = read_phased(lines)
    return base, [(t, s) for t, _, s in phased]


def read_profile(lines):
    base, tagged = read_tagged(lines)
    return base, [s for _, s in tagged]


class Symbolizer:
    def __init__(self, addrs, names, base, size_limit=0x10000000):
        self.addrs, self.names, self.base, self.limit = addrs, names, base, size_limit

    def __call__(self, absolute):
        if absolute == 0:
            return None
        off = absolute - self.base
        if off < 0 or off >= self.limit or not self.addrs:
            return OUTSIDE
        i = bisect.bisect_right(self.addrs, off) - 1
        return self.names[i] if i >= 0 else OUTSIDE


def report(samples, sym, top=40, out=sys.stdout):
    self_count = collections.Counter()
    incl = collections.Counter()
    stacks = collections.Counter()
    for pc, lr, f1, f2 in samples:
        fpc = sym(pc) or OUTSIDE
        # The caller: the first frame record's return address when there is one, else LR (a leaf).
        callers = [sym(a) for a in (f1 or lr, f2)]
        callers = [c for c in callers if c]
        self_count[fpc] += 1
        for name in {fpc, *(c for c in callers), sym(lr) or fpc}:
            incl[name] += 1
        stacks[" <- ".join([fpc] + callers[:2])] += 1
    n = max(len(samples), 1)
    print(f"{len(samples)} samples", file=out)
    print(f"\n== self (top {top}) ==", file=out)
    for name, c in self_count.most_common(top):
        print(f"{100.0 * c / n:6.2f}%  {c:7d}  {name}", file=out)
    print(f"\n== inclusive (top {top}) ==", file=out)
    for name, c in incl.most_common(top):
        print(f"{100.0 * c / n:6.2f}%  {c:7d}  {name}", file=out)
    print(f"\n== stacks (top {top}) ==", file=out)
    for name, c in stacks.most_common(top):
        print(f"{100.0 * c / n:6.2f}%  {c:7d}  {name}", file=out)
    return self_count, incl, stacks


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("profile")
    ap.add_argument("--elf")
    ap.add_argument("--nm", default="aarch64-none-elf-nm")
    ap.add_argument("--symbols", help="a saved 'nm -C -n --defined-only' listing instead of --elf")
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--phase", default="", help="keep only these phase tags (b s n i t), e.g. t or it")
    a = ap.parse_args(argv)
    if a.symbols:
        with open(a.symbols, encoding="utf-8", errors="replace") as f:
            addrs, names = read_symbols(f)
    elif a.elf:
        nm = subprocess.run([a.nm, "-C", "-n", "--defined-only", a.elf], check=True, capture_output=True, text=True)
        addrs, names = read_symbols(nm.stdout.splitlines())
    else:
        ap.error("--elf or --symbols")
    with open(a.profile, encoding="utf-8", errors="replace") as f:
        base, phased = read_phased(f)
    sym = Symbolizer(addrs, names, base)
    tags = sorted({t for t, _, _ in phased})
    # v1.1-perf-lab: one report per thread (profile_fifo = 1).
    for tag in tags:
        mine = [(p, s) for t, p, s in phased if t == tag]
        if len(tags) > 1:
            print(f"\n######## {THREAD_NAMES.get(tag, tag)} ########")
        phases = collections.Counter(p for p, _ in mine)
        if set(phases) != {"?"}:
            # 720p60 step 3: where the main loop was, over all of this thread's samples.
            total = max(len(mine), 1)
            print("phases: " + ", ".join(f"{PHASE_NAMES.get(p, p)} {100.0 * c / total:.1f}%"
                                         for p, c in sorted(phases.items(), key=lambda kv: -kv[1])))
        if a.phase:
            mine = [(p, s) for p, s in mine if p in a.phase]
            print(f"--phase {a.phase}: {len(mine)} samples kept")
        report([s for _, s in mine], sym, a.top)


if __name__ == "__main__":
    main()
