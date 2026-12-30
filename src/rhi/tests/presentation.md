# RHI window and presentation checks

Use the [test build](README.md#build-and-run). For native runs, open a Windows
desktop session, [select an adapter](README.md#select-an-adapter) and continue
in the same PowerShell session.

```powershell
$runner = "src/rhi/tests/run_swapchain_checks.py"
$swap = "$bin/origo-rhi-swapchain-tests.exe"
$draw = "$bin/origo-rhi-triangle-tests.exe"
$native = @("--backend", $backend, "--adapter", $adapter)
$trace = @()
if ($backend -eq "vulkan") { $trace = @("--api-dump") }
```

A pinned UUID or LUID prevents fallback. On failure the window host lists
candidates and rejection reasons. Vulkan runs synchronization validation.
Leave `$trace` empty to skip the second run with API dump. D3D12 needs the
deployed [Debug Layer](README.md#validation-evidence).

## Controlled checks

These Core cases check mode propagation and error handling without a GPU.
Use native checks below to confirm surface support.

```powershell
ctest @tests -R '^origo-rhi-(contract-window-|window-logs$|(vulkan|d3d12)-presentation$)'
```

| CTest name | Required behavior |
|---|---|
| `origo-rhi-contract-window-present-modes` | Reject unknown modes before the backend, never retry a rejected request and preserve FIFO (default), MAILBOX and IMMEDIATE through rebuild. |
| `origo-rhi-contract-window-host-settlement` | Settle the same frame through failed Begin, rejected submission, return and presentation retries. |
| `origo-rhi-vulkan-presentation` | Check swapchain extension and queue requirements, feature chain preservation, modes with and without present fences, query errors, lost support on rebuild and a first generation fence completing after the second. |
| `origo-rhi-d3d12-presentation` | Check DXGI queries and creation arguments with controlled COM results for unsupported features, query failure and device removal. |

### Vulkan generation retirement

In the controlled Vulkan test, vary the instance extensions, matching device
extension and feature bit. Check the enabled feature chain and the reported
retirement rule. Keep Win32 replacement overlapping. A serial provider needs
different evidence before retiring a generation.

| Serial case | Required outcome |
| --- | --- |
| No queued present | Finish outstanding work, release the predecessor and create with a null predecessor. |
| Queued with present fences | Wait for graphics, acquisition and every pending present. A failed wait must leave the predecessor intact. Retry after the wait can succeed. |
| Queued without present fences | Reject a drawable rebuild before retirement. Count an image return, suboptimal result and enqueued errors too. Check zero successor attempts and no early destruction of views, synchronization objects or borrows. |

Exercise both serial sequences. First replace an unused intermediate
generation. Then queue one presentation on each of A, B and C. Hold back
A's fence, then B's, and verify each successful wait precedes destruction
and each destruction precedes creation. Do not count an acquire fence as
a present fence. Continue on C and check its final drain separately.

Use the window contract cases `drain-diagnostic`, `drain-fallback` and
`present-diagnostic` to fail reporting after the native operation. Check
retention of parents, storage and images without a second presentation
or invented progress. The Windows Vulkan test separately fails the
diagnostic allocation and checks native destruction under retention and
confirmed loss.

Fail the shutdown suffix after an ordinary drain failure. Verify the
original error reaches the caller whether the fallback succeeds or fails.
Fail the first timeline wait report after confirmed loss in both explicit
and implicit teardown. Neither path may claim completion or quarantine
known loss as unknown. For a rejected present, retry the same acquisition
and completion point without another submission, for both output and
return. An enqueued error consumes the token and still requires a drain.

Keep final shutdown separate from replacement. Closing
and recreating on the same binding cannot bypass missing evidence.

An empty drawable can still defer. Device idle at final shutdown alone cannot
justify runtime replacement. After retirement, fail both native creation and
image enumeration. Check that acquisition reports out of date until a retry
publishes a new generation.

## Win32 lifecycle and settlement

On Windows, link `origo::rhi` and include `<origo/rhi/win32/Surface.h>` for
`origo::rhi::win32::CreateSurface(instance, {hwnd, hinstance})`. Keep the
window and the presentation-enabled instance alive until the surface is
destroyed. App hosts can continue to use `window.CreateSurface(instance)`.

Build `origo_rhi_public_headers` and check that each `Surface.h` has its own
translation unit. Compile a consumer using a named `origo::rhi::Win32WindowHandle`
and another using braces. The old creation member and an unrelated window
type must both fail to compile even with the platform header included.
Check that including `<origo/app/Window.h>` does not pull in that header.

Run `ctest @tests -R '^origo-rhi-surface-creation$'` for the Win32 creation contract.
It uses a valid hidden window, checks the by-value signature and rejects instances
without presentation. Test-local Vulkan functions check that offscreen instances skip
extension enumeration. They also check required extension names,
native errors and destruction order, including a failed or empty adapter query.
D3D12 uses the deployed runtime and leaves the window with the host.

Build `origo-rhi-swapchain-tests` for clear. For drawing add `origo-rhi-triangle-tests`
with a [matching shader profile](offscreen.md#drawtriangle-and-graph-timing).
Neither needs an application or RenderGraph.

```powershell
$window = "src/rhi/tests/run_window_checks.py"
python -B $window @native @trace --test-program $swap --output "$out/window-clear"
if ($LASTEXITCODE) { throw "Window clear failed" }
python -B $window @native @trace --test-program $draw --draw-triangle --output "$out/window-draw"
```

The runner and host must attach to a temporary desktop without switching the
input desktop. The manifest marks `desktop-pixels` as `notRun`. Extended
`origo-rhi-window-clear-<backend>` and `origo-rhi-window-triangle-<backend>`
check both sequences and host logs there, enabling the D3D12 Debug Layer
when deployed. Use the commands above for Vulkan layer evidence.

| `--case` | Sequence |
|---|---|
| `resize-minimize-restore` | Resize, minimize, restore, resize twice more and send Escape. The clear switches from red to cyan on restore. |
| `close-minimized` | Send `WM_CLOSE` while minimized. |

For **visible pixels**, repeat with `--desktop-pixels` and fresh outputs on
an unlocked desktop, one run at a time. The runner raises the window without
activating it and samples five interior points and the bottom-right edge.
To drive either executable manually, pass `--window` and `@native`, then
press Escape or close the window.

Keep `manifest.json` and logs for device, driver, layers, sizes, samples,
frame identities, pipeline reuse and generation releases. Vulkan API dumps
trace acquisition, command pools, recording, submission, presentation and
retirement. D3D12 checks DXGI release order.

For graph or host changes run `origo-rendergraph-execution`,
`origo-viewer-window-settlement`, `origo-hub-frame` and
`origo-viewer-offscreen-settlement` where available. The last also runs
without the Viewer window. For cancellation, shutdown or timeout changes add
`origo-viewer-offscreen-cancel-timeout`. Require a controlled child exit with
a protected pending batch and cancellation diagnostic. Outer timeout,
unwinding, crash or ordinary success fail this check.

## Swapchain checks

Run the [device setup](#rhi-window-and-presentation-checks) first.
`origo-rhi-swapchain-tests` uses a hidden Win32 window. After cancellation
at acquisition or recording, each scenario continues, rebuilds or closes.
The default suite also checks chained rebuilds and object ownership.

```powershell
python -B $runner @native @trace --test-program $swap --output "$out/swapchain"
```

Keep the manifest and per-case logs for each validation mode. Repeat `--case`
to select scenarios. `--timeout` sets the per-process deadline. To run one
case directly on the selected device, use the native executable.

```powershell
& $swap cancel-acquire-continue @native
```

### Vulkan rebuilds

With the [Vulkan setup](#rhi-window-and-presentation-checks), trace two
resizes on one device and surface.

```powershell
python -B $runner @native --test-program $swap --case rebuild-chain-immediate `
    --api-dump --output "$out/immediate"
```

Require IMMEDIATE on every generation. Check surface mode queries and creation
attempts after selection, predecessor, extent and per-present fence waits
before reuse or destruction. Each old generation must retire by its own fences.

CTest includes two native wait faults that the runner enables only with
`--case native-shutdown-device-lost` or `--case native-rebuild-collect-error`.
The rebuild fault can skip without present fences.

### D3D12 rebuilds

Repeat [device selection](README.md#select-an-adapter) and [setup](#rhi-window-and-presentation-checks)
for `d3d12`. Use one adapter for all three cases.

```powershell
python -B $runner @native --test-program $swap --case rebuild-chain-fifo `
    --case rebuild-chain-immediate --case rebuild-chain-mailbox --output "$out/dxgi"
```

A test-only COM observer forwards calls to the selected factory and swapchain.
Compare `dxgiCalls` with each generation, acquisition, present and queue-tail release.

| Mode | Expected calls |
|---|---|
| FIFO | Skip the tearing query and present with `(1, 0)`. |
| IMMEDIATE | Require a positive tearing query, `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING` at creation and both resizes, and `(0, DXGI_PRESENT_ALLOW_TEARING)` on every present. |
| MAILBOX | Reject before the query. |

### Interpret IMMEDIATE rejection

Vulkan may lack enabled present fences or surface support for IMMEDIATE.
DXGI may report no tearing support. Require the corresponding diagnostic,
child exit 3 and no window work. Record `immediateRejected: true`, the reason
and zero frames as a capability rejection. Query or shutdown failures fail
the check. Only presented frames demonstrate presentation. These tests do
not measure scanout.

## Check an external Vulkan window provider

This is an experimental source build. Use a separate provider project with a
dedicated, disjoint input directory. Set `ORIGO_RHI_WINDOW=EXTERNAL`, enable
Vulkan alone and append one local INTERFACE target to
`ORIGO_RHI_WINDOW_PROVIDERS` before adding Origo. Keep the host, library and
build outputs outside that input directory. Origo does not locate packages.

Use canonical absolute paths and publish only the entry header through the
default `FILE_SET HEADERS`. Set these properties on the interface target.

| Property | Input |
| --- | --- |
| `PROVIDER_ROOT` | Dedicated directory containing exactly the four files below |
| `PROVIDER_PLATFORM`, `PROVIDER_BACKEND` | Target system name and `Vulkan` |
| `PROVIDER_ENTRY_HEADER` | Public platform entry taking a typed window value |
| `PROVIDER_ENTRY_SOURCE` | Adapter compiled once by `origo_rhi` |
| `PROVIDER_BORROW_HEADER` | Single private definition of `detail::WindowBorrow` |
| `PROVIDER_VULKAN_SOURCE` | Platform extension name and surface operation compiled once by `origo_rhi_vulkan` |
| `PROVIDER_VULKAN_INCLUDES`, `PROVIDER_VULKAN_DEFINITIONS` | Optional include directories and simple definitions for that operation only |
| `PROVIDER_NATIVE_LINK` | Optional single imported static library target for the final link |

Keep the two implementation sources beside the private header outside the
public include directory. Use the instance backend's virtual operation on the
owner thread. Borrow the window once by const reference for that call only.
Keep the window and instance alive through surface destruction. A native leaf
must declare the same `PROVIDER_PLATFORM`, one existing `IMPORTED_LOCATION`
for all configurations and no configuration remapping or usage requirements.
Use a normal private link from RHI. The host links the entry target and
`origo::rhi`. Check the final map for the native reference and its definition.

The Vulkan operation source also defines the internal
`GetPlatformSwapchainReplacement()` for that provider. Check the selected
policy in the final link. A NONE build must have no reference to it.

The controlled host must finish its target changes in a finite sequence of
directory actions, including deferred calls. The final check runs when the
top-level deferred queue drains. Leave the check registered and avoid a
second callback that waits for the same empty queue. The selected native
leaf must remain visible at the top level.

Configure each source directory only once in the EXTERNAL build, even across
different parents. CMake lists children by source path. Reusing one source
directory with different binary directories makes the ownership check
ambiguous, so even a clean repeated directory fails configuration. Test both
orders with a helper that forwards an implementation source, then restore a
single unrelated helper and check both implementation objects.

CMake hides directory-local imports from a parent. The root and globally
visible imports are checked directly. In an additional child directory that
declares local imports, arrange to record their sources before scope exit.
Engine directories register this check automatically through
`origo_source_tree()` in external builds. For a host directory outside that
registration, use this internal helper in the declaring scope.

```cmake
include("${ORIGO_SOURCE_DIR}/cmake/ExternalSurface.cmake")
origo_watch_surface_inputs("${CMAKE_CURRENT_SOURCE_DIR}")
```

The child records its local imports when its own deferred queue drains. A
local import without a record fails configuration. A helper may supply
unrelated files. It must never forward an entry source, private header or
platform operation through its interface. Test both direct and nested
deferred link changes after import, with and without a native leaf. Check the
restored final link and map. An operation that references an external symbol
still needs its definition even when the leaf property is empty.

Exercise both an embedding project with engine tests off and a separate Origo
top-level build with `BUILD_TESTING=ON` and `ORIGO_BUILD_RENDERGRAPH=ON`.
For the latter use `CMAKE_PROJECT_Origo_INCLUDE` to supply the targets at
`project()` exit. Disable windowed applications and the Windows ABI probe.
Inspect the compilation database, preprocessed definitions, actual includes,
library members, final symbols and `ctest --show-only=json-v1` before running.

| Window | Presentation / Win32 macros | Vulkan tests with a backend |
| --- | --- | --- |
| `NONE` | 0 / 0 | Offscreen instance rejection |
| `WIN32` | 1 / 1 | Win32 creation, Vulkan presentation and native windows |
| `EXTERNAL` | 1 / 0 | Vulkan presentation and the independent provider host |

Keep the window contract tests, Mesh indirect contract and graph execution
tests in each applicable engine build. Check missing and duplicate files,
wrong target ownership, platform header leakage, altered link visibility and
a missing native symbol. Restore the inputs and repeat the checks. Verify
zero native window operations with presentation disabled. For a refusal-only
provider, require the exact operation and error on repeated enabled calls.
Use a real window implementation to check successful creation and release.
