# Shader tests

These checks verify the offline shader toolchain, shared C++/Slang layouts, incremental build
recovery and compute readback. See [Running Origo checks](../../../TESTING.md) for general build
setup, Core and Extended selections, and exit codes. Run commands from the repository root.

## Offline toolchain checks

The offline check opens both deployed containers using the generated IDs and layout signatures.
It needs a native Windows x64 compiler toolchain and no graphics device. For a clean CPU-only
build, use a separate directory with explicit profiles:

```powershell
$offline = "build/shader-toolchain"
cmake -S . -B $offline -G "Visual Studio 18 2026" -A x64 `
    -DBUILD_TESTING=ON -DORIGO_BUILD_SHADERC=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF `
    "-DORIGO_SHADER_PROFILES=spirv_1_6;sm_6_6"
cmake --build $offline --config Debug --target origo-shader-toolchain-tests
ctest --test-dir $offline -C Debug -R '^origo-shader-toolchain$' --no-tests=error --output-on-failure
ctest --test-dir $offline -C Debug -R '^origo-shader-(shared-layout|spirv-debug-info)$' --no-tests=error --output-on-failure
python -B src/shader/tests/verify_incremental_recovery.py $offline --configuration Debug
```

For archived files, pass full paths to `WriteBuffer.orsc` and `DrawTriangle.orsc` in that order
to `origo-shader-toolchain-tests`. Both must provide the built profiles. The recovery script
temporarily removes generated files; use an isolated Visual Studio build.

External projects under `src/shader/tests/consumer` exercise the public shader function with
default or custom deployment, and standalone reader, math and RHI builds. See
[Consumer builds](../../../.github/workflows/consumer-builds.yml) and run
`python tools/check_reader_only.py` on Linux when changing reader-only dependencies or headers.

## Compute readback

For Windows GPU checks, enable a matching backend and profile plus Math (provided by RenderScene
or enabled with `ORIGO_BUILD_MATH=ON`). Build `origo-write-buffer-readback` and run
`ctest @tests -R '^origo-shader-write-buffer-'`. RenderGraph adds `-graph` cases.

The [triangle programs](../../rhi/tests/offscreen.md#drawtriangle-and-graph-timing) use their own
shader target and do not require Math. An external host compiler can be selected with
`ORIGO_SHADERC_EXECUTABLE` instead of building the compiler in-tree.
