@echo off
rem Build kill-com-port.exe with MSVC (no .NET required).
rem Locates Visual Studio via vswhere, loads the x64 build environment, compiles a
rem single static-CRT native exe with an embedded requireAdministrator manifest.
setlocal enabledelayedexpansion

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo [ERROR] vswhere.exe not found. Install Visual Studio with the C++ workload.
  exit /b 1
)

rem Delayed expansion (!VSWHERE!) so the "(x86)" parenthesis in the path is not parsed
rem as the closing paren of this for/in block.
set "VSPATH="
for /f "usebackq delims=" %%i in (`""!VSWHERE!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath"`) do set "VSPATH=%%i"
if not defined VSPATH (
  echo [ERROR] No Visual Studio with the C++ ^(VC++^) toolset was found.
  echo         Install "Desktop development with C++" via the Visual Studio Installer.
  exit /b 1
)

rem 2>nul: VS's own vcvars scripts emit a harmless bare-name "vswhere" stderr line.
call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (
  echo [ERROR] Failed to initialize the VS x64 build environment.
  exit /b 1
)

pushd "%~dp0"
cl /nologo /std:c++17 /EHsc /O2 /MT /W4 /DUNICODE /D_UNICODE kill-com-port.cpp /Fe:kill-com-port.exe ^
   /link /SUBSYSTEM:CONSOLE /MANIFEST:EMBED /MANIFESTUAC:"level='requireAdministrator' uiAccess='false'" advapi32.lib setupapi.lib shell32.lib
set "RC=%errorlevel%"
if exist kill-com-port.obj del /q kill-com-port.obj
popd

echo.
if "%RC%"=="0" (
  echo [OK] Built %~dp0kill-com-port.exe
) else (
  echo [FAIL] Build failed with exit code %RC%
)
exit /b %RC%
