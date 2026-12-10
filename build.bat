@echo off
setlocal EnableDelayedExpansion

set "VCVARS="
for %%P in (
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files (x86)\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files (x86)\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
) do (
    if exist %%P (
        set "VCVARS=%%~P"
        goto :found_msvc
    )
)

echo Error: Could not locate Visual Studio vcvars64.bat.
exit /b 1

:found_msvc
call "%VCVARS%" >nul 2>&1

del /q "zxspectrum.old.exe" >nul 2>&1
if exist "zxspectrum.exe" (
    del /q "zxspectrum.exe" >nul 2>&1
    if exist "zxspectrum.exe" move /y "zxspectrum.exe" "zxspectrum.old.exe" >nul 2>&1
)

if not exist "win32_sdl2\SDL2.lib" (
    echo EXPORTS > "win32_sdl2\SDL2.def"
    for /f "skip=19 tokens=4" %%A in ('dumpbin /exports SDL2.dll') do (
        if not "%%A"=="" if not "%%A"=="Summary" (
            echo %%A >> "win32_sdl2\SDL2.def"
        )
    )
    lib /nologo /def:"win32_sdl2\SDL2.def" /machine:x64 /out:"win32_sdl2\SDL2.lib" >nul
)

cl /nologo /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /DZX_WIN32_CUSTOM_MAIN ^
   /I "win32_sdl2" /I "src" ^
   src\z80.c src\spectrum.c ^
   /Fe:"zxspectrum.exe" ^
   /link /NOLOGO /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup "win32_sdl2\SDL2.lib"

set "ERR=%ERRORLEVEL%"
del /q z80.obj spectrum.obj >nul 2>&1
exit /b %ERR%
