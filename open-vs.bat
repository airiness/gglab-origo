@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "preset=windows-vs2026-x64"
if not "%~1"=="" set "preset=%~1"
if not "%~2"=="" goto usage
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
if not defined vsDir goto missingStudio

set "sdkParent=%SystemDrive%\VulkanSDK"
if defined VULKAN_SDK (
    call :hasVulkan14
    if not errorlevel 1 goto configure
    for %%D in ("%VULKAN_SDK%\..") do set "sdkParent=%%~fD"
)
for /d %%D in ("%sdkParent%\*" "%SystemDrive%\VulkanSDK\*") do (
    set "VULKAN_SDK=%%~fD"
    call :hasVulkan14
    if not errorlevel 1 goto configure
)
echo Set VULKAN_SDK to an installed Vulkan 1.4 SDK with x64 libraries. 1>&2
goto failed

:hasVulkan14
if not exist "%VULKAN_SDK%\Lib\vulkan-1.lib" exit /b 1
findstr /b /l /c:"#define VK_VERSION_1_4 " "%VULKAN_SDK%\Include\vulkan\vulkan_core.h" >nul 2>&1
exit /b %errorlevel%

:configure
echo Configuring %preset% with Vulkan SDK "%VULKAN_SDK%"
set "cmake=%vsDir%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
"%cmake%" --preset "%preset%" -S "%~dp0." -U "Vulkan_*"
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
echo Install Visual Studio with x64 C++ tools and C++ CMake tools for %preset%. 1>&2

:failed
pause
exit /b 1
