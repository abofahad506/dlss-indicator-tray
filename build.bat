@echo off
setlocal
cd /d "%~dp0"

set "REQUESTED=%~1"
if /i "%REQUESTED%"=="msvc" goto :check_msvc
if /i "%REQUESTED%"=="mingw" goto :check_mingw
if not "%REQUESTED%"=="" (
    echo Usage: build.bat [msvc^|mingw]
    exit /b 1
)

where cl >nul 2>&1
if %errorlevel%==0 goto :msvc

where g++ >nul 2>&1
if %errorlevel%==0 goto :mingw

if exist "C:\msys64\ucrt64\bin\g++.exe" (
    set "PATH=C:\msys64\ucrt64\bin;%PATH%"
    goto :mingw
)
if exist "C:\msys64\mingw64\bin\g++.exe" (
    set "PATH=C:\msys64\mingw64\bin;%PATH%"
    goto :mingw
)

echo No C++ compiler found. Install Visual Studio Build Tools or MSYS2 UCRT64.
exit /b 1

:check_msvc
where cl >nul 2>&1
if errorlevel 1 (
    echo Error: MSVC cl.exe not found in PATH.
    exit /b 1
)
goto :msvc

:check_mingw
where g++ >nul 2>&1
if errorlevel 1 (
    if exist "C:\msys64\ucrt64\bin\g++.exe" set "PATH=C:\msys64\ucrt64\bin;%PATH%"
)
where g++ >nul 2>&1
if errorlevel 1 (
    echo Error: MinGW g++.exe not found in PATH.
    exit /b 1
)
goto :mingw

:mingw
echo === MinGW x64 build ===
g++ -dumpmachine | findstr /b /i "x86_64" >nul
if errorlevel 1 (
    echo Error: MinGW toolchain is not x86_64.
    exit /b 1
)
set "BUILD_RC=0"
windres resource.rc -O coff -o resource.res.o
if errorlevel 1 set "BUILD_RC=1"
if "%BUILD_RC%"=="0" (
    g++ -municode -std=c++17 -Wall -Wextra -Wpedantic -Os -s -static -mwindows ^
        -fno-exceptions -fno-rtti -fstack-protector-strong -D_FORTIFY_SOURCE=2 ^
        -DUNICODE -D_UNICODE ^
        main.cpp resource.res.o -o DlssIndicatorTray.exe ^
        -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va ^
        -luser32 -lgdi32 -ladvapi32 -lshell32
    if errorlevel 1 set "BUILD_RC=1"
)
del resource.res.o 2>nul
if not "%BUILD_RC%"=="0" exit /b %BUILD_RC%
goto :done

:msvc
echo === MSVC x64 build ===
if defined VSCMD_ARG_TGT_ARCH (
    if /i not "%VSCMD_ARG_TGT_ARCH%"=="x64" (
        echo Error: Expected x64 MSVC environment, got %VSCMD_ARG_TGT_ARCH%.
        exit /b 1
    )
)
set "BUILD_RC=0"
rc /nologo /fo resource.res resource.rc
if errorlevel 1 set "BUILD_RC=1"
if "%BUILD_RC%"=="0" (
    cl /nologo /std:c++17 /utf-8 /W4 /permissive- /O1 /MT /guard:cf ^
        /D_UNICODE /DUNICODE main.cpp resource.res ^
        /link /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup /MANIFEST:NO ^
        /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /GUARD:CF /CETCOMPAT ^
        user32.lib gdi32.lib advapi32.lib shell32.lib ^
        /OUT:DlssIndicatorTray.exe
    if errorlevel 1 set "BUILD_RC=1"
)
del resource.res main.obj 2>nul
if not "%BUILD_RC%"=="0" exit /b %BUILD_RC%
goto :done

:done
echo.
for %%I in (DlssIndicatorTray.exe) do echo Built: %%~zI bytes (%%~fI)
exit /b 0
