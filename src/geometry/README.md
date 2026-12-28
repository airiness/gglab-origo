# Procedural geometry

Link `origo::geometry` and include `<origo/geometry/ProceduralGeometry.h>`. The library
depends on `origo::math`. It returns owned positions, normals, triangle indices,
local bounds and contiguous triangle ranges. Invalid dimensions, unrepresentable
meshes and invalid subdivision counts return an empty optional.

Plane faces +Y. Cube has six flat-shaded faces. Sphere and Torus wrap by index.
Cylinder has separate side, bottom and top sections with split rim normals.
Applications supply materials, identities, transforms and scene edits.

## CPU checks

Use a fresh build directory from the repository root. In PowerShell with VS 2026:

```powershell
$b = "build/geometry-cpu"
cmake -S . -B $b -G "Visual Studio 18 2026" -A x64 -DBUILD_TESTING=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF -DORIGO_BUILD_VIEWER=OFF `
    -DORIGO_BUILD_GEOMETRY=ON
cmake --build $b --config Release --target origo-geometry-tests all_verify_interface_header_sets
ctest --test-dir $b -C Release --output-on-failure --no-tests=error -R '^origo-geometry'
```

Core checks shape, winding, unit normals, seams, indices, sections and bounds.
Extended adds invalid inputs, count and byte overflow, collapsed triangles and
asymmetric subdivisions. Viewer and [Foundry](../../apps/geometry-foundry/README.md)
enable the library automatically.

For integration, configure a separate build with `ORIGO_BUILD_RENDER=ON` and testing
enabled. Build `origo-viewer-geometry-tests` and run `ctest` with
`-R '^generate-viewer-geometry$'` even if Viewer and both backends are disabled.
With Viewer enabled, also follow [the fixed-shot comparison](../../apps/viewer/tests/acceptance.md)
using a reference from before the change.
