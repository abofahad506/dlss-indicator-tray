@echo off
setlocal

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
    echo Error: vswhere.exe not found at "%VSWHERE%".
    exit /b 1
)

set "VSINSTALL="
for /f "usebackq tokens=*" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    set "VSINSTALL=%%I"
)

if not defined VSINSTALL (
    echo Error: No Visual Studio installation with C++ x64 build tools found.
    exit /b 1
)

set "VCVARS=%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo Error: vcvars64.bat not found at "%VCVARS%".
    exit /b 1
)

call "%VCVARS%" >nul
if errorlevel 1 (
    echo Error: Failed to initialize MSVC x64 environment.
    exit /b 1
)

call "%~dp0build.bat" msvc
exit /b %errorlevel%
