# Geometry Foundry CPU replay

The console program advances a fixed number of simulation ticks. Its only Origo
libraries are the application-local simulation and [procedural geometry](../../src/geometry/README.md).
The simulation uses Math and Core. The host supplies advancement requests and
owns any sampling schedule. No window, device, shader compiler or live service is needed.

## Build and verify

From the repository root in PowerShell with VS 2026, use a fresh build directory.
For VS 2022 substitute `Visual Studio 17 2022`.

```powershell
$b = "build/foundry-cpu"
cmake -S . -B $b -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF -DORIGO_BUILD_VIEWER=OFF `
    -DORIGO_BUILD_FOUNDRY=ON
cmake --build $b --config Release --target origo-foundry-replay origo-foundry-tests origo-geometry-tests
ctest --test-dir $b -C Release --output-on-failure --no-tests=error -R '^origo-(foundry|geometry)'
$exe = "$b/Release/origo-foundry-replay.exe"
$recipes = "apps/geometry-foundry/recipes"
& $exe "$recipes/one-tick-lifetime.txt"
& $exe "$recipes/last-slot.txt"
& $exe "$recipes/rain.txt" "$b/rain-first.txt"
& $exe "$recipes/rain.txt" "$b/rain-next.txt" "$b/rain-first.txt"
```

Use a new output path per run. The optional second argument writes the canonical
inputs, geometry summaries, initial checkpoint and every completed tick. A third
argument compares the finished trace against a prior file, exactly, in order.
The reader accepts LF and CRLF. All three files are read in binary mode so a
Windows SUB byte (0x1A) cannot conceal trailing events or trace records.
Exit 1 reports a failure, including the first differing lines or a missing record.
The input file alone drives replay. Disabling trace output skips checkpoint sorting
and I/O. Compare traces on the same build and floating-point environment.

- **One Tick Lifetime** has one birth at 121 and contact at 122. Sampling odd ticks
  from 119 to 124 sees it once. Even ticks miss it.
- **Last Slot** replaces one falling cube with 1,024 cubes at tick 122. The final
  6,144 sections are logical demand. No instance or upload has been requested.
- **Rain** exercises 1,000 continuous candidates in 60 ticks, clearance, rejection,
  a stop and a final burst. It ends with 769 births, 768 deaths and 232 rejections.

Core checks these paths against a slow ID-ordered model, reverses dense storage,
changes host cadence and verifies a corrupted trace. The replay file test runs the
CLI with both line endings and checks extra records on both sides. Extended adds longer
mixed-emitter runs. Run the program with `BUILD_TESTING=OFF` by building only
`origo-foundry-replay` in a separate configuration.

## Recording format

`Recording::Record` accepts resolved semantic events. `Save` and `Load` use
whitespace-separated fields. The header fixes the simulation, random algorithm,
shape table, units and priority rules for a run starting empty at tick zero.

```text
foundry-cpu-1 tickHz liveCapacity seed maxCandidatesPerTick endTick eventCount
tick serial emitter configure shape randomMaterial lifetimeTicks size radius gravity x y z vx vy vz spread speedSpread spin
tick serial emitter burst count
tick serial emitter rate candidatesPerSecond
tick serial emitter clear
```

Ticks start at one and cannot decrease. Positive serials increase across the whole
recording. The configure serial identifies the payload for future births. The
default is a stationary launch at (0,1,0) of a 0.5 m cube with radius 0.25 m,
gravity 9.81 m/s², fixed material zero, no age limit, scatter or spin.
Lengths are metres. Velocity is in m/s. Gravity is a nonnegative downward
acceleration. Zero lifetime disables age expiry. The size scales a unit mesh
independently of the contact radius.

Shapes are `plane`, `cube`, `sphere`, `cylinder`, `torus`, or `mixed` (equal weights
over the last four primitives). Curved meshes use 32×16, 32 and 48×20 subdivisions
respectively, with torus radii 0.375 and 0.125. Material flag 1 samples uniformly
from four logical slots. SplitMix64 mixing folds the seed, emitter, emission,
ordinal and channel/sample counter in order. The top 53 bits select a value
in [0,1). Independent position and velocity components use symmetric uniform
offsets with the given half widths. Initial yaw is uniform around +Y. A signed
uniform angular velocity bounded by spin (rad/s) rotates around world +X before
applying the result to the yawed object.

A burst snapshots its payload at the event. Continuous emission follows bursts
using the final settings for that tick. Positive rate changes carry the remainder.
Rate zero stops emission and discards the remainder. Clear removes only prior
survivors of the named emitter, preserving counters and new requests. Clear takes
priority over descending contact, then age expiry. Contact requires strictly
negative vertical velocity and a centre at or below the radius at the completed
tick. The decision uses integer age and tick frequency. Ambiguous signs are
resolved from the launch data without a tolerance on height or velocity.
Pause consumes no events.
A single step consumes the next tick and preserves pause.

Batch numbers start at one per emitter for nonempty batches. Admission follows
emitter, batch and zero-based ordinal. Capacity rejection consumes the candidate
key. Accepted objects receive increasing 64-bit IDs local to the run. Dense
indices can change on removal. The tick and per-tick candidate limits are each
at most 2³²−1, bounding all cumulative counts. Exceeding the declared candidate
budget fails the step before mutation. Traces grow with the sum of live counts
and events, so reserve full tracing for bounded runs.
