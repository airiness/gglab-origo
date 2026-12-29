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
