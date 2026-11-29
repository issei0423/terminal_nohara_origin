@echo off
rem Build nterm.exe on Windows.  usage: build.bat [msvc^|gcc]
setlocal
if /i "%1"=="gcc" goto mingw
if /i "%1"=="msvc" goto findmsvc
where cl >nul 2>nul && goto msvc
where gcc >nul 2>nul && goto mingw
:findmsvc
where cl >nul 2>nul && goto msvc
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" goto nocc
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
if not defined VSDIR goto nocc
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul || goto nocc
:msvc
cl /nologo /O2 /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS src\win32.c src\term.c src\side.c /Fe:nterm.exe /link /SUBSYSTEM:WINDOWS user32.lib gdi32.lib imm32.lib shell32.lib || exit /b 1
del /q win32.obj term.obj side.obj 2>nul
cl /nologo /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS /Isrc tests\test_side.c src\side.c /Fe:test_side.exe || exit /b 1
del /q test_side.obj side.obj 2>nul
goto done
:mingw
gcc -std=c99 -O2 -Wall -Wextra -municode -mwindows -o nterm.exe src\win32.c src\term.c src\side.c -lgdi32 -limm32 -lshell32 -s || exit /b 1
gcc -std=c99 -Wall -Wextra -Isrc -o test_side.exe tests\test_side.c src\side.c || exit /b 1
goto done
:nocc
echo No C compiler found. Install Visual Studio Build Tools (C++) or MinGW-w64.
exit /b 1
:done
echo Built nterm.exe
