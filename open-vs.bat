@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "workspace=all"
set "requestedPreset="
set "interactive="
if "%~1"=="" goto selectWorkspace
if "%~1"=="windows-x64" goto readPreset
if "%~1"=="windows-vs2026-x64" goto readPreset
if not "%~1"=="--preset" (
    set "workspace=%~1"
    shift /1
)
if "%~1"=="" goto checkArguments
if not "%~1"=="--preset" goto usage
if "%~2"=="" goto usage
shift /1

:readPreset
set "requestedPreset=%~1"
shift /1

:checkArguments
if not "%~1"=="" goto usage
if not [%1]==[] goto usage
goto selectStudio

:selectWorkspace
if not [%1]==[] goto usage
set "interactive=1"
echo Origo Development Workspace
echo.
echo 1. All
echo 2. RHI
echo 3. RenderGraph
echo 4. Viewer
echo.
call :readMenuChoice 1234 "Select a workspace [1-4, Enter for All]"
if errorlevel 5 exit /b 1
if not errorlevel 1 exit /b 0
if errorlevel 4 (
    set "workspace=viewer"
) else if errorlevel 3 (
    set "workspace=rendergraph"
) else if errorlevel 2 (
    set "workspace=rhi"
)

:selectStudio
if /i "%workspace%"=="sandbox" (
    echo The Sandbox workspace is retired. Use rhi or rendergraph for graphics checks. 1>&2
    exit /b 2
)
set "filterName="
if "%workspace%"=="rhi" set "filterName=RHI"
if "%workspace%"=="rendergraph" set "filterName=RenderGraph"
if "%workspace%"=="viewer" set "filterName=Viewer"
if not "%workspace%"=="all" if not defined filterName goto usage
if defined requestedPreset (
    if not "%requestedPreset%"=="windows-vs2026-x64" if not "%requestedPreset%"=="windows-x64" goto usage
)

set "vs2026Dir="
set "vs2022Dir="
if not "%requestedPreset%"=="windows-x64" call :detectStudio "[18.0,19.0)" vs2026Dir
if not defined interactive if defined vs2026Dir goto useVS2026
if not "%requestedPreset%"=="windows-vs2026-x64" call :detectStudio "[17.0,18.0)" vs2022Dir
if not defined vs2026Dir (
    if defined vs2022Dir goto useVS2022
    goto missingStudio
)
if not defined vs2022Dir goto useVS2026

echo.
echo Visual Studio version
echo.
echo 1. Auto (prefer VS 2026)
echo 2. VS 2026
echo 3. VS 2022
echo.
call :readMenuChoice 123 "Select a Visual Studio version [1-3, Enter for Auto]"
if errorlevel 4 exit /b 1
if not errorlevel 1 exit /b 0
if errorlevel 3 goto useVS2022

:useVS2026
set "vsDir=%vs2026Dir%"
set "preset=windows-vs2026-x64"
set "solutionName=Origo.slnx"
goto configure

:useVS2022
set "vsDir=%vs2022Dir%"
set "preset=windows-x64"
set "solutionName=Origo.sln"

:configure
echo Using CMake preset %preset%
set "cmake=%vsDir%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
set "buildDir=%~dp0build\%preset%"
set "viewerOptions="
if "%workspace%"=="viewer" (
    set "buildDir=%~dp0build\%preset%-viewer"
    set "viewerOptions=-DORIGO_BUILD_VIEWER=ON -DORIGO_BUILD_HUB=OFF -DORIGO_BUILD_SHADER_SAMPLE=OFF"
)
rem Existing build directories may still have Sandbox enabled in the cache.
"%cmake%" --preset "%preset%" -S "%~dp0." -B "%buildDir%" -DORIGO_BUILD_SANDBOX=OFF %viewerOptions%
if errorlevel 1 goto failed
set "solution=%buildDir%\%solutionName%"
if not exist "%solution%" (
    echo CMake did not generate "%solution%". 1>&2
    goto failed
)
set "openPath=%solution%"
if not defined filterName goto open

set "pythonCommand=python"
py -3 -c "import sys; sys.exit(sys.version_info < (3, 8))" >nul 2>&1
if not errorlevel 1 set "pythonCommand=py -3"
%pythonCommand% -c "import sys; sys.exit(sys.version_info < (3, 8))" >nul 2>&1
if errorlevel 1 (
    echo Install Python 3.8 or newer to generate the solution filter. 1>&2
    goto failed
)
%pythonCommand% "%~dp0tools\generate_vs_filter.py" "%solution%" "%workspace%"
if errorlevel 1 goto failed
set "openPath=%buildDir%\Origo.%filterName%.slnf"

:open
echo Opening "%openPath%"
start "" "%vsDir%\Common7\IDE\devenv.exe" "%openPath%"
if errorlevel 1 goto failed
exit /b 0

:readMenuChoice
rem Read redirected input one byte at a time so each menu leaves the next answer available.
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -Command ^
    "$ErrorActionPreference = 'Stop'; trap { [Console]::Error.WriteLine($_.Exception.Message); exit 255 };" ^
    "[Console]::Write('%~2 ');" ^
    "if ([Console]::IsInputRedirected) { $stream = [Console]::OpenStandardInput() };" ^
    "while ($true) {" ^
    "    if ($null -ne $stream) {" ^
    "        $byte = $stream.ReadByte();" ^
    "        if ($byte -eq 13) { continue };" ^
    "        if ($byte -lt 0) { [Console]::WriteLine(); exit 0 };" ^
    "        $key = [char]$byte;" ^
    "    } else { $key = $Host.UI.RawUI.ReadKey('IncludeKeyDown,NoEcho,AllowCtrlC').Character };" ^
    "    if ($key -eq [char]3) { [Console]::WriteLine(); exit 0 };" ^
    "    if ($key -eq [char]13 -or $key -eq [char]10) { $key = [char]'1' };" ^
    "    $selection = '%~1'.IndexOf($key) + 1;" ^
    "    if ($selection -gt 0) { [Console]::WriteLine($key); exit $selection }" ^
    "}"
exit /b %errorlevel%

:detectStudio
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer" >nul 2>&1
if errorlevel 1 exit /b 0
if exist ".\vswhere.exe" (
    for /f "delims=" %%I in ('.\vswhere.exe -latest -version "%~1" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath') do (
        if exist "%%I\Common7\IDE\devenv.exe" if exist "%%I\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" set "%~2=%%I"
    )
)
popd
exit /b 0

:usage
echo Usage: open-vs.bat [all ^| rhi ^| rendergraph ^| viewer] [--preset ^<preset^>] 1>&2
echo        open-vs.bat ^<preset^> 1>&2
echo Presets: windows-vs2026-x64, windows-x64 1>&2
exit /b 2

:missingStudio
if not defined requestedPreset (
    echo Install Visual Studio 2026 or 2022 with x64 C++ tools and C++ CMake tools. 1>&2
) else (
    echo Install Visual Studio with x64 C++ tools and C++ CMake tools for %requestedPreset%. 1>&2
)

:failed
if defined interactive pause
exit /b 1
