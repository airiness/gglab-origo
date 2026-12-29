#requires -Version 7.0
param(
    [Parameter(Mandatory)][string]$Engine,
    [Parameter(Mandatory)][string]$Output,
    [string[]]$Requests = @(
        'app_pacing', 'app', 'window_submission', 'app_entry',
        'profiling', 'graph_profile', 'measurement_report',
        'capture', 'capture_io', 'graph_capture', 'profile_projection',
        'render', 'rendergraph', 'render_session'
    ),
    [string]$InitialCache
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$enginePath = (Resolve-Path -LiteralPath $Engine).Path
$root = (New-Item -ItemType Directory -Path $Output).FullName
$cacheArgs = @()
if ($InitialCache) {
    $cacheArgs = @('-C', (Resolve-Path -LiteralPath $InitialCache).Path)
}
Get-Command cmake, ninja, cl, dumpbin | Select-Object Name, Source, Version |
    Export-Csv "$root/tools.csv"

function Invoke-ConsumerStep([string]$Stage, [string]$Tool, [string[]]$Arguments) {
    $result.stage = $Stage
    $result.exitCode = $null
    $log = "$directory/$Stage.log"
    @{ cwd = "$PWD"; tool = $Tool; arguments = $Arguments } |
        ConvertTo-Json -Compress | Add-Content "$directory/commands.jsonl"
    & $Tool @Arguments *> $log
    $result.exitCode = $LASTEXITCODE
    if ($LASTEXITCODE -ne 0) {
        throw "$Stage exited with $LASTEXITCODE. See $log"
    }
    $result.lastSuccess = $Stage
}

function Test-ConsumerInputs {
    $result.stage = 'dependencies'
    $result.exitCode = $null
    $includes = Get-Content "$build/includes-Release.txt"
    foreach ($path in $includes) {
        $relative = [IO.Path]::GetRelativePath($enginePath, $path).Replace('\', '/')
        if ($relative -match '^apps/' -or ($relative -match '^src/' -and
            ($relative -notmatch '/include$' -or $relative -match '/tests/'))) {
            throw "Unexpected engine include directory $path"
        }
    }
    $link = Select-String -LiteralPath "$directory/build.log" -SimpleMatch '/out:consumer.exe'
    if (!$link) { throw 'No MSVC executable link command in the verbose build log' }
    $link.Line | Set-Content "$directory/link.txt"
    if ($link.Line -match 'origo[-_][\w-]*(test|viewer|hub|imgui)[\w-]*\.lib') {
        throw 'Unexpected app, UI or test link. See link.txt'
    }
    if ($request -eq 'app') {
        foreach ($library in 'app', 'platform', 'rhi', 'app_pacing') {
            if ($link.Line -notmatch "origo_$library\.lib") {
                throw "Missing $library in link.txt"
            }
        }
        if ($link.Line -match 'origo_(window_submission|app_input|rendergraph|render|render_session)\.lib') {
            throw 'Unexpected graph, scene or UI dependency in link.txt'
        }
    }
    if ($request -eq 'window_submission') {
        foreach ($library in 'window_submission', 'rendergraph', 'rhi') {
            if ($link.Line -notmatch "origo_$library\.lib") {
                throw "Missing $library in link.txt"
            }
        }
        if ($link.Line -match 'origo_(app\w*|platform\w*|render|render_session)\.lib') {
            throw 'Unexpected host or scene dependency in link.txt'
        }
    }
    $result.lastSuccess = 'dependencies'
}

foreach ($request in $Requests) {
    if ($request -notmatch '^[a-z_]+$') { throw "Invalid request $request" }
    $directory = (New-Item -ItemType Directory -Path "$root/$request").FullName
    $build = "$directory/build"
    $run = "$directory/run"
    $result = [ordered]@{
        request = $request
        lastSuccess = ''
        stage = ''
        exitCode = $null
        error = ''
    }
    try {
        Invoke-ConsumerStep configure cmake (@(
            '-S', $PSScriptRoot, '-B', $build, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
            "-DORIGO_SOURCE_DIR=$enginePath", "-DREQUEST=$request"
        ) + $cacheArgs)
        Invoke-ConsumerStep build cmake @('--build', $build, '--target', 'consumer', '--verbose')
        Test-ConsumerInputs
        Invoke-ConsumerStep deploy cmake @('--install', $build, '--prefix', $run)
        Get-ChildItem -LiteralPath $run -File -Recurse | Get-FileHash -Algorithm SHA256 |
            Export-Csv "$directory/deployment.csv"
        Invoke-ConsumerStep imports dumpbin @('/dependents', "$run/consumer.exe")
        $oldPath = $env:PATH
        Push-Location -LiteralPath $run
        try {
            $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
            Invoke-ConsumerStep run "$run/consumer.exe" @()
        } finally {
            $env:PATH = $oldPath
            Pop-Location
        }
    } catch {
        $result.error = $_.Exception.Message
    }
    [pscustomobject]$result | Export-Csv "$root/results.csv" -Append
    Write-Host "$request $($result.lastSuccess) $($result.error)"
}
if (!$Requests -or (Import-Csv "$root/results.csv" | Where-Object error)) { exit 1 }
