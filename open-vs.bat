@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "workspace=%~1"
if not defined workspace (
    if not "%~2"=="" goto usage
    echo Origo Development Workspace
    echo.
    echo 1. All
    echo 2. Sandbox
    echo 3. RHI
    echo 4. RenderGraph
    echo.
    "%SystemRoot%\System32\choice.exe" /C 1234 /N /M "Select a workspace [1-4] "
    if errorlevel 5 exit /b 1
    if not errorlevel 1 exit /b 0
    if errorlevel 4 (
        set "workspace=rendergraph"
    ) else if errorlevel 3 (
        set "workspace=rhi"
    ) else if errorlevel 2 (
        set "workspace=sandbox"
    )
)

set "filterName="
if "%workspace%"=="sandbox" set "filterName=Sandbox"
if "%workspace%"=="rhi" set "filterName=RHI"
if "%workspace%"=="rendergraph" set "filterName=RenderGraph"
set "preset=%~1"
if defined filterName (
    set "preset="
    if not "%~2"=="" (
        if not "%~2"=="--preset" goto usage
        if "%~3"=="" goto usage
        if not "%~4"=="" goto usage
        set "preset=%~3"
    ) else if not "%~3"=="" goto usage
) else if not "%~2"=="" goto usage
set "requestedPreset=%preset%"
if not defined preset set "preset=windows-vs2026-x64"

:findStudio
if "%preset%"=="windows-vs2026-x64" (
    set "vsRange=[18.0,19.0)"
    set "solutionName=Origo.slnx"
) else if "%preset%"=="windows-x64" (
    set "vsRange=[17.0,18.0)"
    set "solutionName=Origo.sln"
) else (
    goto usage
)

set "vsDir="
pushd "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer" >nul 2>&1
if errorlevel 1 goto missingStudio
for /f "delims=" %%I in ('.\vswhere.exe -latest -version "%vsRange%" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath') do set "vsDir=%%I"
popd
if defined vsDir goto configure
if defined requestedPreset goto missingStudio
if "%preset%"=="windows-x64" goto missingStudio
set "preset=windows-x64"
goto findStudio

:configure
echo Configuring %preset%
set "cmake=%vsDir%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
"%cmake%" --preset "%preset%" -S "%~dp0."
if errorlevel 1 goto failed
set "buildDir=%~dp0build\%preset%"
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

:usage
echo Usage: open-vs.bat [windows-vs2026-x64 ^| windows-x64] 1>&2
echo        open-vs.bat ^<sandbox ^| rhi ^| rendergraph^> [--preset windows-vs2026-x64 ^| windows-x64] 1>&2
exit /b 2

:missingStudio
if not defined requestedPreset (
    echo Install Visual Studio 2026 or 2022 with x64 C++ tools and C++ CMake tools. 1>&2
) else (
    echo Install Visual Studio with x64 C++ tools and C++ CMake tools for %preset%. 1>&2
)

:failed
pause
exit /b 1
