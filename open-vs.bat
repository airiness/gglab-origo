@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "preset=%~1"
if not "%~2"=="" goto usage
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
if not "%~1"=="" goto missingStudio
if "%preset%"=="windows-x64" goto missingStudio
set "preset=windows-x64"
goto findStudio

:configure
echo Configuring %preset%
set "cmake=%vsDir%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
"%cmake%" --preset "%preset%" -S "%~dp0."
if errorlevel 1 goto failed
set "solution=%~dp0build\%preset%\%solutionName%"
if not exist "%solution%" (
    echo CMake did not generate "%solution%". 1>&2
    goto failed
)
echo Opening "%solution%"
start "" "%vsDir%\Common7\IDE\devenv.exe" "%solution%"
if errorlevel 1 goto failed
exit /b 0

:usage
echo Usage: open-vs.bat [windows-vs2026-x64 ^| windows-x64] 1>&2
exit /b 2

:missingStudio
if "%~1"=="" (
    echo Install Visual Studio 2026 or 2022 with x64 C++ tools and C++ CMake tools. 1>&2
) else (
    echo Install Visual Studio with x64 C++ tools and C++ CMake tools for %preset%. 1>&2
)

:failed
pause
exit /b 1
