# Step detection

How the watch turns accelerometer samples into a step count, and how to tell
whether it is lying to you.

Five files are involved and none of them makes sense alone:

| File                   | Job                                                              |
|------------------------|------------------------------------------------------------------|
| `Imu.h`                | Raw QMI8658 driver. Registers and unit conversion, nothing else. |
| `StepSampler.h`        | Reads the IMU at a fixed rate on its own FreeRTOS task.          |
| `StepCounter.h`        | Turns those samples into cycles, then cycles into steps.         |
| `apps-test/run/AppRun.h` | The screen. Distance, pace, calibration, LOG toggle. Not built by default since 2026-12-01; move it back into `apps/` to use it. |
| `tools/analyze_run.py` | Offline check that the detector counted the right thing.         |

---

## The run that caused all of this

On 2026-08-10 a 2.30 mile run displayed **0.81 mi**. The numbers matter because
every design decision below traces back to them.

|               |                                |
|---------------|--------------------------------|
| True distance | 2.30 mi (3701 m)               |
| True duration | 16:59 (1019 s), a 7:23/mi pace |
| Logged steps  | 1414                           |
| Displayed     | 0.81 mi                        |

The tempting read is "the stride constant is wrong." It is not, and the
arithmetic says so immediately: 3701 m over 1414 steps is **2.62 m per step**.
That is not a stride, it is a long jump. No value of `Settings::runStepMeters`
can be correct here, because the *step count* is wrong.

The elapsed time pins down how wrong. 1414 steps in 1019 s is a cadence of
**83.3/min** — not a running cadence at any pace, let alone 7:23/mi. Double it
and everything lands where it should:

|         | as counted | doubled               |
|---------|------------|-----------------------|
| Steps   | 1414       | 2828                  |
| Cadence | 83.3/min   | 166.5/min             |
| Stride  | 2.62 m     | 1.31 m                |
| Verdict | impossible | textbook for the pace |

83.3/min is a **stride** rate. The arms swung 1414 times; the feet landed 2828
times. Counted over true: 50.0%.

There were two independent bugs, and both had to be fixed.

---

## Bug 1: sampling was bound to the render loop

`AppRun::update()` used to read exactly one IMU sample per main-loop pass.
`loop()`'s period is set by `display.flush()`'s blocking SPI transfer (~13 ms,
measured — see `TARGET_FPS` in Config.h) plus whatever else was pumped that
pass: Net, Bt, the AMS GATT discovery, the catalog GET.

A footfall spike lasts 50–80 ms. At 30 fps that is barely two samples per
spike, and on any frame where flush or a network call ran long it was zero.

This is the same disease as the touch-loss bug, and it has the same cure:
**`StepSampler.h` gives sampling its own FreeRTOS task**, core 0 (APP_CPU),
priority 2, `vTaskDelayUntil` at `STEP_SAMPLE_HZ`. It does not care what the
renderer is doing.

Two things follow from that and are easy to break later:

- **The task measures its own achieved rate** and the run log records it. "Are
  we sampling at 50 Hz" is never again an assumption.
- **The fixed rate is load-bearing.** `STEP_LP_ALPHA` and `STEP_ENV_DECAY` are
  per-*sample* blend factors, so their real time constants are `1/(alpha*Hz)`.
  Feed `StepCounter` from a variable-rate caller and the filter silently
  changes character with frame rate.

`Imu::read()` takes `I2cBus::Guard` internally, which is what keeps this task's
transaction from interleaving with the 2 ms touch task's and Clock's RTC read.
`StepSampler` deliberately does **not** hold its own mutex across that call:
read first, then lock, then publish. Two locks in an order nothing else agrees
on is how deadlocks get built.

---

## Bug 2: the detector counted strides

### Why a wrist is hard

While running, the arm swings **once per stride** but the feet land **twice**.
And at the wrist the arm wins by a wide margin: a hand travelling ~0.5 m at
1.4 Hz experiences roughly 2 g, while footfall impact reaching the wrist is a
few tenths of a g.

So the biggest rhythm in the signal is usually the arm, not the feet, and any
detector that simply finds the dominant rhythm reports half your steps.

### Why fixed thresholds could not fix it

The original detector compared a filtered magnitude against fixed constants
with hysteresis, plus a timeout that force-re-armed if the signal never came
back down. Simulated across 9 cadences x 8 arm-swing amplitudes it read
anywhere from **77% to 248%** of true.

The reason is worth remembering: the force-re-arm timeout had quietly become
the *primary* mechanism. The detector free-ran at the timeout rate whenever the
signal was energetic, which looked correct in the narrow band where that rate
resembled a real cadence and looked like nonsense everywhere else. Signal
amplitude varies roughly 10x between a stroll and a sprint; fixed thresholds
cannot span that, and no amount of tuning rescues them.

### The two-stage design

**Stage 1 — adaptive cycle detection.** Track a decaying max and min of the
filtered magnitude. The threshold is their midpoint; the hysteresis band is a
*fraction* of their difference. Everything rescales with the signal. A cycle is
counted on the downward crossing.

This makes stage 1 well-behaved in a way the old detector never was: across the
same grid it reads **exactly 100% or exactly 50%** — locked cleanly to whichever
oscillation dominates. That is a detector you can build on.

**Stage 2 — is a cycle a stride or a footfall?** Between consecutive cycles,
count local maxima whose rise *and* fall exceed `STEP_SEC_PROM_FRAC` of the
current envelope. Subtract the one that is the cycle itself. What remains is:

- **~1** — the other footfall, sitting in the arm-swing trough. The cycle is a
  **stride**, so it counts as two steps.
- **~0** — nothing between peaks. The cycle is a **footfall**, one step.

Measured separation: **0.00–0.28** with arms still against **0.79–2.40** with
arms swinging. Wide enough that the exact threshold is not delicate.

**The doubling is conditional, and that is the whole point.** Arms do not always
swing — hands in pockets, carrying a bag, pushing a stroller. Then the swing
collapses, stage 1 locks onto footfalls directly, and an unconditional `x2`
would over-count by exactly 2x. A cadence gate (`STEP_STRIDE_MIN_CPM` ..
`STEP_STRIDE_MAX_CPM`) backs the evidence test up, since nothing above ~120
cycles/min can be a stride.

Steps accumulate **incrementally** at whichever multiplier is in force at the
time, so a mid-run mode change never retroactively rewrites a count the user
has already seen.

### Result

Replaying the field run through the current detector:

```
cycles detected   1414 @ 83 cpm    <-- reproduces the logged number exactly
doubling          x2 (evidence 0.96)
steps             2821 / 2827 = 100%
stride implied    1.31 m           (independent calculation: 1.31 m)
```

Across the full grid: **69 of 72 cells within 15%** of true, worst case 34%.
The three weak cells sit at mode boundaries. False positives over 60 s:
0 stationary, 0 gentle fidgeting, 9 vigorous gesturing.

---

## Constants

All in `Config.h`. The two stages are tuned separately.

### Sampling

| Constant         | Value | Notes                                             |
|------------------|-------|---------------------------------------------------|
| `STEP_SAMPLE_HZ` | 50    | ~15x oversampled against a 200 spm footfall rate. |
| `STEP_LP_ALPHA`  | 0.40  | Corner ~5 Hz. **Has a hard floor** — see below.   |

The low-pass corner must stay well above the footfall rate (up to 3.7 Hz).
Filter harder and the footfall content disappears, leaving only arm swing, and
stage 2 has nothing left to detect.

### Stage 1 — cycles

| Constant               | Value | Notes                                                         |
|------------------------|-------|---------------------------------------------------------------|
| `STEP_ENV_DECAY`       | 0.010 | ~2 s envelope relax. Follows a pace change, ignores a stride. |
| `STEP_HYST_FRAC`       | 0.10  | Hysteresis as a fraction of envelope height.                  |
| `STEP_MIN_AMPLITUDE_G` | 0.30  | Below this, not walking. See the tradeoff below.              |
| `STEP_CYCLE_MIN_MS`    | 180   | Debounce between **cycles**, not steps.                       |

`STEP_MIN_AMPLITUDE_G` is the only defence against counting vigorous non-gait
arm movement, and 0.30 is the measured knee, not a guess:

| Value    | Gait accuracy          | Gesturing false positives |
|----------|------------------------|---------------------------|
| 0.20     | 98–99%                 | 198 / min                 |
| **0.30** | **98–99%**             | **9 / min**               |
| 0.40     | slow walk drops to 71% | 0                         |

### Stage 2 — stride or footfall

| Constant              | Value | Notes                                                                |
|-----------------------|-------|----------------------------------------------------------------------|
| `STEP_SEC_PROM_FRAC`  | 0.12  | Prominence for a secondary peak, as a fraction of envelope.          |
| `STEP_SEC_EMA_ALPHA`  | 0.25  | Smoothing on the evidence figure.                                    |
| `STEP_DOUBLE_ON`      | 0.55  | Evidence needed to switch to x2.                                     |
| `STEP_DOUBLE_OFF`     | 0.30  | Evidence below which it switches back. Asymmetric so it cannot flap. |
| `STEP_STRIDE_MIN_CPM` | 25    | Cadence sanity gate on doubling.                                     |
| `STEP_STRIDE_MAX_CPM` | 120   | Above this a cycle cannot be a stride.                               |

### Stride length

| Constant                       | Value       | Notes                                                        |
|--------------------------------|-------------|--------------------------------------------------------------|
| `RUN_STEP_METERS_DEFAULT`      | 0.90        | Only used by a watch that has never calibrated.              |
| `RUN_STEP_METERS_MIN` / `_MAX` | 0.30 / 1.60 | Anatomical bounds. Calibration refuses to save outside them. |

**Editing `RUN_STEP_METERS_DEFAULT` alone does not reach a watch that has run
before.** `Settings::load()` prefers the `"stepm"` copy in NVS. Bump
`RUN_SETTINGS_VERSION` in `Settings.h` alongside it — the same trap the
timezone default hit. Bump it only when you mean to discard every watch's
calibration, since a user who has calibrated has a better number than the
default.

---

## Calibrating stride length

There is no GPS, so distance is `steps x runStepMeters` and that constant has
to come from somewhere real.

1. Run a route whose true length you know — a track, a measured loop.
2. Finish the run (long-press while paused).
3. Tap **CAL** on the idle screen.
4. Dial in the true distance. The screen shows the back-solved stride live.
5. **SAVE**.

The live readout is the actual feature. It shows `= X.XX m / step` and colours
it against the anatomical bounds, so an impossible value announces itself
before you can save it. The 2026-08-10 run would have displayed
`= 2.62 m / step` in orange with *"impossible stride — steps were
UNDER-counted"* underneath: a diagnosis, where a bare distance field would have
silently accepted the number and buried the real defect under a plausible
calibration.

`Settings::saveStepMeters()` writes only the `"stepm"` key rather than calling
`save()`, which would rewrite every setting including the Wi-Fi password. NVS
is flash with a finite erase budget, and calibrating a stride has no business
touching credentials.

**Do not calibrate from a run whose sample rate dipped**, or from one where the
`x1`/`x2` flag was wrong. You would be folding a counting error into the stride
constant, where it becomes invisible.

---

## LOG mode and verifying a run

Everything above about stage 2 is validated against a *synthetic* gait model
whose arm-swing-to-footfall ratio was estimated, not measured. It matches the
one real data point in three independent ways — cycle count, cadence, stride
length — but a logged run is what actually confirms it.

Toggle **LOG** on the Run app's idle screen. It persists in the app's own NVS
namespace via `App::storage()`.

Two files, both written from the main loop — never from the sampler task, since
a LittleFS write blocks for tens of milliseconds and would wreck the very
cadence the log exists to measure:

| File | Contents |
|---|---|
| `/runlog.csv` | One row per second: steps, cycles, cadence, doubling flag, evidence, envelope, achieved sample rate, dyn range, I2C failures. |
| `/runraw.csv` | The **last** `STEP_RAW_CAPTURE_SEC` of raw and filtered magnitude, dumped at run end. |

The raw capture is a RAM ring holding the *tail* of the run rather than the
head, because the head is you fumbling with the watch and the tail is you
actually running at a steady pace. Each run truncates the previous files.

Pull both off LittleFS and run:

```
python3 tools/analyze_run.py runraw.csv runlog.csv --true-miles 2.30
```

It reports the dominant frequency in the raw signal, states whether that is a
stride rate or a footfall rate, checks that stage 2 agreed, and cross-checks
the resulting stride length against the distance you give it. Standard library
only, no numpy.

**Read the sample rate first.** If it dipped below 90% of `STEP_SAMPLE_HZ`,
nothing else in the log means anything yet — fix the starvation before tuning a
single constant.

### Reading the result

| Symptom | Meaning |
|---|---|
| Sample rate below target | Sampler task is being starved. Nothing else is diagnosable until this is fixed. |
| Dominant peak at stride rate, log says `x1` | Stage 2 failed. Step count is half. Check `evidence` against `STEP_DOUBLE_ON`. |
| Dominant peak at footfall rate, log says `x2` | Stage 2 false-triggered. Step count is double. |
| `doubling` flips mid-run | Either you changed how your arms were moving, or evidence sat between `_ON` and `_OFF` and flapped. |
| Step count sane, distance wrong | *Now* it is the stride constant. Calibrate. |

The Run app surfaces the two most important of these on screen: the idle recap
shows achieved sample rate and the `x1`/`x2` flag, and while running with LOG on
the live line shows rate, I2C failures, the flag and the evidence figure.

---

## Known limits

- **Rhythmic non-gait arm movement inside a started run will register.**
  `STEP_MIN_AMPLITUDE_G` is the only defence and it is already at the knee of
  its tradeoff — raising it starts dropping genuine slow walking first.
- **Stage 2 has three weak cells** at the boundary between modes, worst 34% off.
  They sit where the evidence figure is near `STEP_DOUBLE_ON`.
- **All grid figures are simulation.** One logged real run, analysed with the
  script above, is worth more than the entire table.
- **`AppImuTest` disagrees with the Run app on purpose.** It keeps its own
  `StepCounter` fed from `update()` at render-loop rate, so its filter and
  envelope have different time constants. Its live `|a|` bar and axis readout
  are exact and are what the screen is for; its step count is not a reference.
