# Origo

Origo is a modular real-time rendering framework for standalone apps and external engines.
The host owns the main loop, graphics device, and presentation. We're building Origo from
scratch, drawing on our experiments in [GGLab](https://github.com/airiness/graphics-gadget-lab).

Double-click **Courtyard** in Origo Hub to launch the Viewer, shown here with the
[Profiler](apps/viewer/README.md#interactive-profiler) open.

[<img src="assets/media/hub.png" width="52%" alt="Origo Hub with Courtyard selected">](assets/media/hub.png)
[<img src="assets/media/viewer.png" width="45%" alt="Origo Viewer with the Profiler open">](assets/media/viewer.png)

## Roadmap

Checked milestones have passed Windows acceptance tests.

- [x] Shared RHI for Vulkan and Direct3D 12, with windowed and offscreen rendering
- [x] Shader toolchain, RenderGraph, and Graph Inspector
- [x] Incremental RenderScene updates and an interactive Viewer with CPU and GPU profiling
- [x] GPU geometry addressing, frustum culling, and work generation
- [ ] GPU-driven indirect drawing and visibility buffer
- [ ] Shared RayScene and RayQuery
- [ ] glTF asset loading, materials, and lighting
- [ ] Viewer v1 with scene saving, reloading, and offscreen replay
- [ ] Temporal rendering, Lab experiments, and GPU scaling

## Windows requirements

- Windows x64 and Visual Studio 2022 or 2026 with x64 MSVC, a Windows SDK, and C++ CMake tools
- CMake 3.24+ for VS 2022 or 4.2+ for VS 2026
- Python 3.8+

CMake downloads dependencies from GitHub and NuGet during initial setup.
The default build enables both backends. The Vulkan SDK is optional, but Hub and Viewer
require `vulkan-1.dll` even with D3D12. Vulkan needs a loader and driver that support Vulkan 1.4.

## Quick start

### Visual Studio

Run [open-vs.bat](open-vs.bat), choose a workspace, then press **F5**.
The launcher uses Visual Studio's bundled CMake and prefers VS 2026.

| Workspace | Direct command | F5 launches |
|---|---|---|
| All (default) | `.\open-vs.bat all` | Origo Hub |
| Viewer | `.\open-vs.bat viewer` | Origo Viewer |
| Geometry Foundry | `.\open-vs.bat foundry` | [Geometry Storm](apps/geometry-foundry/README.md#geometry-storm) |

### PowerShell

For VS 2026, run these commands from the repository root with CMake on `PATH`.

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop --target origo-hub
.\build\windows-vs2026-x64\Develop\origo-hub.exe
```

For VS 2022, replace `windows-vs2026-x64` with `windows-x64` and `vs2026-develop` with `develop`.

## Documentation

[Hub](apps/hub/README.md) · [Viewer](apps/viewer/README.md) · [Testing](TESTING.md) · [Coding style](CODING_STYLE.md)
