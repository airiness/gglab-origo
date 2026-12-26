# Shader tests

Run PowerShell from the repository root. Use the offline checks for compiler,
layout or deployment changes and [compute readback](#compute-readback) for GPU execution.

## Offline toolchain checks

Use an isolated Windows x64 build because recovery temporarily removes generated
files. With both GPU backends disabled, specify both profiles explicitly.
For VS 2022, replace `Visual Studio 18 2026` with `Visual Studio 17 2022`.

```powershell
$offline = "build/shader-toolchain"
cmake -S . -B $offline -G "Visual Studio 18 2026" -A x64 `
    -DBUILD_TESTING=ON -DORIGO_BUILD_SHADERC=ON `
    -DORIGO_ENABLE_VULKAN=OFF -DORIGO_ENABLE_D3D12=OFF `
    "-DORIGO_SHADER_PROFILES=spirv_1_6;sm_6_6"
cmake --build $offline --config Debug --target origo-shader-toolchain-tests
ctest --test-dir $offline -C Debug --no-tests=error --output-on-failure `
    -R '^origo-shader-(toolchain|shared-layout|spirv-debug-info)$'
python -B src/shader/tests/verify_incremental_recovery.py $offline --configuration Debug
```

The host opens both deployed containers using generated IDs and layout signatures.
To check archived files, pass full paths to `WriteBuffer.orsc` then `DrawTriangle.orsc`
to `origo-shader-toolchain-tests`. Both must include the configured profiles.

Recovery must reproduce the original bytes. The next build must leave the
generated files untouched. See `$offline/shader-recovery-evidence/Debug` for logs.

The [consumer builds](../../../.github/workflows/consumer-builds.yml) cover default
and custom deployment plus standalone reader, Math and RHI builds. Run
`python tools/check_reader_only.py` on Linux after reader dependency or header changes.

## Compute readback

Use the [Windows test build](../../../TESTING.md#running-origo-checks) with a
matching backend and shader profile. RenderScene supplies Math, or enable
`ORIGO_BUILD_MATH=ON` directly. RenderGraph adds `-graph` cases.

```powershell
cmake --build $build --config $config --target origo-write-buffer-readback
ctest @tests -R '^origo-shader-write-buffer-'
```

[DrawTriangle](../../rhi/tests/offscreen.md#drawtriangle-and-graph-timing) has its own
shader target and needs no Math. Use `ORIGO_SHADERC_EXECUTABLE` to supply an
external host compiler for either workload.
