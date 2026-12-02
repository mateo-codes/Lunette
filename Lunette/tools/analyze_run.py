#!/usr/bin/env python3
"""
Analyse a run captured by the watch's LOG mode.

    python3 tools/analyze_run.py runraw.csv [runlog.csv] [--true-miles 2.30]

Pull both files off the watch (they live at / on LittleFS as runraw.csv and
runlog.csv) after finishing a run with LOG turned on in the Run app.

WHAT THIS IS FOR
Verifying, against real data, that the step detector is counting the right
thing. The detector works in two stages: stage 1 counts cycles of whatever
rhythm dominates the wrist signal, and stage 2 decides whether a cycle is a
stride (two steps) or a footfall (one). Stage 2 is the part that can silently
halve or double a run, and it is tuned against a synthetic gait model, so it
wants confirming on a real wrist.

This script reads the dominant frequency out of the raw capture, says whether
it is a stride rate or a footfall rate, and then checks that stage 2 agreed --
and cross-checks the resulting stride length against a distance you know.

Only depends on the standard library; no numpy required.
"""

import argparse
import cmath
import csv
import math
import sys

METERS_PER_MILE = 1609.344


def read_raw(path):
    """runraw.csv: '# comment' lines, then i,mag_mg,dyn_mg."""
    mag, dyn = [], []
    with open(path, newline="") as f:
        for row in csv.reader(l for l in f if not l.startswith("#")):
            if not row or row[0] == "i":
                continue
            try:
                mag.append(int(row[1]) / 1000.0)
                dyn.append(int(row[2]) / 1000.0)
            except (ValueError, IndexError):
                continue
    return mag, dyn


def read_log(path):
    rows = []
    with open(path, newline="") as f:
        rdr = csv.DictReader(l for l in f if not l.startswith("#"))
        for r in rdr:
            try:
                rows.append({k: float(v) for k, v in r.items() if v not in (None, "")})
            except ValueError:
                continue
    return rows


def dft_spectrum(x, fs, fmin=0.4, fmax=6.0, resolution=0.01):
    """
    Goertzel-style direct evaluation over a frequency grid.

    A full FFT would need zero-padding to resolve stride (~1.4Hz) from footfall
    (~2.8Hz) with only 1000 samples; evaluating the transform directly on a fine
    grid over the narrow band we care about is simpler, exact, and fast enough
    at this size.
    """
    n = len(x)
    mean = sum(x) / n
    # Hann window, to stop spectral leakage from smearing the two peaks together.
    win = [0.5 - 0.5 * math.cos(2 * math.pi * i / (n - 1)) for i in range(n)]
    xw = [(v - mean) * w for v, w in zip(x, win)]

    out = []
    f = fmin
    while f <= fmax:
        acc = 0j
        step = -2j * math.pi * f / fs
        for i, v in enumerate(xw):
            acc += v * cmath.exp(step * i)
        out.append((f, abs(acc) / n))
        f += resolution
    return out


def local_peaks(spec, count=4):
    peaks = []
    for i in range(1, len(spec) - 1):
        if spec[i][1] > spec[i - 1][1] and spec[i][1] >= spec[i + 1][1]:
            peaks.append(spec[i])
    peaks.sort(key=lambda p: -p[1])
    return peaks[:count]


def bar(frac, width=40):
    n = max(0, min(width, int(round(frac * width))))
    return "#" * n + "." * (width - n)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("raw", help="runraw.csv from the watch")
    ap.add_argument("log", nargs="?", help="runlog.csv from the watch (optional)")
    ap.add_argument("--fs", type=float, default=50.0, help="sample rate (STEP_SAMPLE_HZ)")
    ap.add_argument("--true-miles", type=float, default=None,
                    help="the distance you actually covered, for a stride cross-check")
    args = ap.parse_args()

    mag, dyn = read_raw(args.raw)
    if len(mag) < 64:
        sys.exit(f"{args.raw}: only {len(mag)} samples, need at least 64")

    fs = args.fs
    print(f"raw capture : {len(mag)} samples @ {fs:.0f}Hz = {len(mag)/fs:.1f}s")
    print(f"|a| range   : {min(mag):+.2f} .. {max(mag):+.2f} g   mean {sum(mag)/len(mag):.2f} g")
    print(f"dyn range   : {min(dyn):+.2f} .. {max(dyn):+.2f} g")
    print()

    # ---- the decisive part ------------------------------------------------
    spec = dft_spectrum(mag, fs)
    peaks = local_peaks(spec)
    if not peaks:
        sys.exit("no spectral peaks found in 0.4-6Hz; was the watch actually moving?")

    top_f, top_a = peaks[0]
    print("dominant frequencies in |a| (0.4-6 Hz)")
    for f, a in peaks:
        print(f"  {f:5.2f} Hz  {a:7.4f}  {bar(a / top_a)}"
              f"   ({f*60:5.0f} cycles/min)")
    print()

    # Is there significant energy at exactly twice the dominant peak? That is
    # the footfall component sitting on top of a stride-rate arm swing.
    def amp_near(freq, tol=0.12):
        cands = [a for f, a in spec if abs(f - freq) <= tol]
        return max(cands) if cands else 0.0

    harm = amp_near(top_f * 2)
    sub = amp_near(top_f / 2)
    print(f"energy at 2x dominant ({top_f*2:.2f} Hz): {harm:.4f}  "
          f"({100*harm/top_a:.0f}% of dominant)")
    print(f"energy at 1/2 dominant ({top_f/2:.2f} Hz): {sub:.4f}  "
          f"({100*sub/top_a:.0f}% of dominant)")
    print()

    # ---- verdict ----------------------------------------------------------
    print("=" * 68)
    if sub > 0.35 * top_a:
        print("VERDICT: dominant peak looks like the FOOTFALL rate, with a")
        print(f"  visible arm-swing component at {top_f/2:.2f} Hz below it.")
        print(f"  Implied cadence: {top_f*60:.0f} steps/min.")
        print("  The detector is counting the right thing. Threshold tuning is")
        print("  the remaining lever; no redesign needed.")
        implied_spm = top_f * 60
    else:
        print("VERDICT: the signal is dominated by ONE oscillation at")
        print(f"  {top_f:.2f} Hz ({top_f*60:.0f} cycles/min), with"
              f" {100*harm/top_a:.0f}% at twice that.")
        if top_f * 60 < 120:
            print()
            print("  That rate is too low to be footfalls at running pace, so this")
            print("  is almost certainly the ARM SWING -- one cycle per stride.")
            print("  => cycles are STRIDES, so each must count as two steps.")
            print(f"  => true cadence is about {top_f*120:.0f} steps/min.")
            print()
            print("  The firmware handles this: StepCounter's stage 2 should have")
            print("  detected it and switched to x2. Check the 'doubling' line in the")
            print("  run log summary below -- if it did NOT read x2 for essentially")
            print("  the whole run, the step count is half and stage 2 is the bug.")
            implied_spm = top_f * 120
        else:
            print(f"  {top_f*60:.0f} cycles/min is a plausible footfall cadence, so")
            print("  the detector is probably counting footfalls correctly.")
            implied_spm = top_f * 60
    print("=" * 68)
    print()

    # ---- per-second log ---------------------------------------------------
    if args.log:
        rows = read_log(args.log)
        if rows:
            hz = [r["sample_hz"] for r in rows if r.get("sample_hz", 0) > 0]
            steps = rows[-1].get("steps", 0)
            dur = rows[-1].get("sec", 0)
            cycles = rows[-1].get("cycles", 0)
            fails = rows[-1].get("fails", 0)
            dbl = [r.get("doubling", 0) for r in rows]
            ev = [r.get("evidence", 0) for r in rows]
            amp = [r.get("amplitude", 0) for r in rows]
            print(f"run log     : {len(rows)} rows, {dur:.0f}s, {steps:.0f} steps"
                  f" from {cycles:.0f} cycles")
            if hz:
                print(f"sample rate : min {min(hz):.1f}  mean {sum(hz)/len(hz):.1f}  "
                      f"max {max(hz):.1f} Hz   (target {fs:.0f})")
                if min(hz) < fs * 0.9:
                    print("  ** rate dipped below 90% of target -- the sampler task is")
                    print("     being starved. Fix that before tuning anything else. **")
            print(f"i2c failures: {fails:.0f}")

            # The doubling decision is the other thing that can silently halve
            # a run, so report how much of it was spent in each mode.
            if dbl:
                frac = sum(1 for d in dbl if d >= 1) / len(dbl)
                print(f"doubling    : x2 for {frac:.0%} of the run "
                      f"(evidence mean {sum(ev)/len(ev):.2f}, "
                      f"envelope {sum(amp)/len(amp):.2f} g)")
                if 0.05 < frac < 0.95:
                    print("  ** the mode CHANGED mid-run. Either you genuinely")
                    print("     changed how your arms were moving, or the evidence")
                    print("     sat near STEP_DOUBLE_ON/OFF and flapped. Check the")
                    print("     evidence column against those two constants. **")
            if dur > 0:
                print(f"logged cadence: {steps/dur*60:.0f} spm"
                      f"   vs spectrum-implied {implied_spm:.0f} spm")
                ratio = (implied_spm) / (steps / dur * 60) if steps else 0
                if ratio > 1.6:
                    print(f"  ** counting {1/ratio:.0%} of real steps "
                          f"-- ratio {ratio:.2f}x **")
            print()

            if args.true_miles:
                meters = args.true_miles * METERS_PER_MILE
                print(f"stride cross-check against {args.true_miles:.2f} true miles"
                      f" ({meters:.0f} m)")
                if steps:
                    s = meters / steps
                    ok = 0.30 <= s <= 1.60
                    print(f"  as counted ({steps:.0f} steps): {s:.2f} m/step"
                          + ("  <-- plausible" if ok else "  <-- IMPOSSIBLE"))
                    if ok:
                        print("  Step count and distance agree. If the watch still")
                        print("  showed the wrong distance, the stride constant is")
                        print("  simply uncalibrated -- use the Run app's CAL screen.")
                    else:
                        # Only worth offering the alternative when the count is
                        # already known to be wrong. Printing it unconditionally
                        # invites reading a second "plausible" as a second option,
                        # when for a healthy run it is just half the right answer.
                        print("  The step count is wrong, not the stride. Testing the")
                        print("  usual suspect -- stage 2 failing to double:")
                        s2 = meters / (steps * 2)
                        print(f"  if doubled ({steps*2:.0f} steps): {s2:.2f} m/step"
                              + ("  <-- plausible, so that is the bug"
                                 if 0.30 <= s2 <= 1.60 else "  <-- still wrong, look elsewhere"))


if __name__ == "__main__":
    main()
