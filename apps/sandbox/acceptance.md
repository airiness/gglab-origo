# Step 0 acceptance record

Scope: Windows x64, Vulkan 1.4, VS 2026 Develop, the checked-in [red/cyan recipe](recipes/step0-red-cyan.json) and [window checks](tests/run_window_checks.py). Each window/offscreen pair used the same explicit UUID. These are execution results, not capability predictions.

| Adapter (UUID) | Vulkan / driver | Window: sync + API dump | Present retirement observed | Strict offscreen + offline verify |
|---|---|---|---|---|
| NVIDIA GeForce RTX 3060 (`18b9c71a-164e-2c97-1590-b88d840f7049`) | 1.4.303 / 577.19 | 17/17 + 17/17 | `VK_EXT_swapchain_maintenance1` present fences | red 35/35 @ graphics 1; cyan 35/35 @ graphics 2 |
| Intel UHD Graphics 770 (`868080a7-0400-0000-0002-000000000000`) | 1.4.323 / 101.7088 | 17/17 + 17/17 | base WSI: reacquire fence on rebuild, device idle at exit | red 35/35 @ graphics 1; cyan 35/35 @ graphics 2 |

- **Window:** two real Win32 lifecycle sequences, six acquired-image cancellation cases and nine injected faults. No acquire/submit/present while minimized. Both *shutdown-only* faults followed successful red and cyan presentations; the sandbox exited 1 with the failing operation and raw result. Separate API traces showed the real fallback wait before device destruction. Both shutdown cases also passed in Release on both adapters, in both modes (8 runs). Device loss and wait failure were simulated, not induced in the driver. Base WSI has no independent completion signal for the final present.
- **Offscreen:** the strict captures observed the validation layer with synchronization enabled, no relevant diagnostic, two `uint8[5,7,4]` artifacts, pitch 28 and the passing 2×2 offset/padding fixture. Separate API dumps on both adapters showed two attachment clears, two copies, two submits and two timeline waits; zero acquire/present calls. The synchronous offscreen success path already confirms each submission before mapping; it has no outstanding present to drain at shutdown.
- **Negative controls:** with an empty explicit layer search path on the RTX 3060, both arrays still matched but strict capture exited 1 at `synchronization validation`. Replacing cyan with red in a copy of a good run failed offline at cyan (0,0). Pixel-only capture and verification passed without requiring validation. Eleven CPU tests passed, including synthetic late diagnostics and incorrect pixels with a clean validation log.
- **Desktop pixels, separate observation:** a DPI-aware `GetPixel` probe sampled only the unobscured center of the sandbox client on the desktop. On each adapter it read RGB `255,0,0` then `0,255,255`, and `0,255,255` again after resize and after minimize/restore. Both processes closed normally. This is a measured desktop sample, not a human sign-off or a full-window pixel comparison. The background suite makes no desktop-pixel claim.
- **Not qualified here:** RTX 5080, AMD integrated graphics, full Renderer features (mesh/task, bindless, AS, RayQuery), and recovery from a physical device loss. The window tests do not force every possible WSI driver result.

## Evidence and reproduction

Local run root: `build/runs/merge-acceptance/`. Each of `rtx3060/` and `uhd770/` contains `window/` (per-case logs and manifest), `offscreen/` (strict manifest, NPYs, loader log), `offscreen-trace/`, `release-shutdown/` and `desktop/`. The local archive `build/runs/merge-acceptance.zip` contains those records, the desktop probe and the controls; generated logs are not source files.

| Fingerprint | SHA-256 |
|---|---|
| Develop sandbox | `f875784763bcbb6aafcd2162c70d625238986f551fd4669a7cf4e002af62608f` |
| Release sandbox | `7ff599da8cb363938951113e0ae086e3d7d2217cd9df227c13ae19c8d13df503` |
| Recipe | `578e0372cdee9e17b14840cc16bed13ac5e8675d1a4a45b6c0674a4852a94f11` |
| Local evidence archive | `15dba195a8f6d1c4e89280ddbdc0e5683ecb5e25f84d10ded5c25b973fb97a76` |

From the repository root in a Windows desktop session with Vulkan SDK layers, choose a UUID from `--list-adapters` and a **new** result directory per adapter. For a separate human observation use plain `--window`, not the background suite.

```powershell
cmake --build --preset vs2026-develop
$gpu = '18b9c71a-164e-2c97-1590-b88d840f7049'
$out = 'build/runs/replay-rtx3060'
python apps/sandbox/tests/run_window_checks.py --adapter $gpu --output "$out/window" --api-dump
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --adapter $gpu --output "$out/offscreen"
python apps/sandbox/tools/run_clear_recipe.py --strict-validation --verify "$out/offscreen"
python -m unittest discover -s apps/sandbox/tests
```
