# Origo

## Introduction

[GGLab (Graphics Gadget Lab)](https://github.com/airiness/graphics-gadget-lab)
is a Windows playground for graphics experiments. Drawing on that experience,
we created Origo in a separate repository to build a real-time renderer from
scratch for embedding in standalone apps and external engines. The host owns
the main loop, graphics device, and presentation.

## Roadmap

Checked milestones have passed their Windows acceptance tests.

- [x] Vulkan Sandbox with window presentation and offscreen readback
- [x] Shared Vulkan and Direct3D 12 RHI, shader toolchain, and draw and compute support
- [x] RenderGraph v0 on both backends
- [x] Sandbox case switching and Graph Inspector on both backends
- [ ] Incremental RenderScene updates, GPU-driven geometry, and initial Viewer
- [ ] Shared RayScene and RayQuery
- [ ] glTF asset loading, materials, and lighting
- [ ] Viewer v1 with scene editing, saving, and offscreen reproduction
- [ ] Temporal rendering, graphics Lab experiments, and GPU scaling optimizations

## Windows requirements

- Windows x64 with Visual Studio 2022 or 2026. Install the x64 MSVC tools, a
  Windows SDK, and C++ CMake tools.
- CMake 3.24 or newer for VS 2022, or 4.2 or newer for VS 2026. The launcher
  uses the CMake bundled with the selected Visual Studio installation.
- Python 3.8 or newer for the default presets and solution filters.

The default Windows presets enable both graphics backends. CMake downloads
their pinned dependencies and the supporting tools during configuration.

- **Vulkan** — Vulkan-Headers, Vulkan-Loader sources for the import library, and
  Vulkan Memory Allocator (VMA).
- **Direct3D 12** — D3D12 Agility SDK and D3D12 Memory Allocator (D3D12MA).
- **Shaders and utilities** — Slang, DXC, nlohmann/json, and GLM.
- **Hub, Viewer and optional Sandbox overlay** — Dear ImGui.

Allow access to GitHub and NuGet on the first configure to fetch missing packages.
The Vulkan SDK is optional for the default Windows build. Executables linked to
the Vulkan backend need the system `vulkan-1.dll` at startup even when running
with D3D12. To run Vulkan, use a loader and graphics driver that support Vulkan 1.4.

## Open in Visual Studio

Run [open-vs.bat](open-vs.bat) without arguments to choose **All**, **Sandbox**,
**RHI**, **RenderGraph**, or **Viewer**. If both Visual Studio versions are
installed, choose **Auto**, **VS 2026**, or **VS 2022**. Auto prefers VS 2026.
Each run refreshes the solution and opens the selected workspace.

In **All**, press F5 with no arguments to open [Origo Hub](apps/hub/README.md).
Choose a Viewer scene, a Sandbox case or a GPU adapter console task. Return to
the Hub to run another choice in the same debug session. If Visual Studio remembers
a previous startup project, select **origo-hub** once.

**All** shares a build directory with the Sandbox, RHI, and RenderGraph filters.
**Viewer** opens its filter from a separate build directory with `origo-viewer`
as the startup project.

From PowerShell, run `.\open-vs.bat sandbox --preset windows-x64` to open the
Sandbox workspace in VS 2022. The filter excludes Hub. If F5 points to a library
or `ZERO_CHECK`, right-click **origo-sandbox** and choose **Set as Startup Project**
once in that filter. All keeps its own startup selection.

With CMake on `PATH`, build and launch the Sandbox from PowerShell.

```powershell
cmake --preset windows-vs2026-x64
cmake --build --preset vs2026-develop --target origo-sandbox
.\build\windows-vs2026-x64\Develop\origo-sandbox.exe
```

For VS 2022, use `windows-x64` to configure, `develop` to build, and
`build/windows-x64` in the launch path.
