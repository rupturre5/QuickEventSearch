@echo off
rem Builds QuickEventSearch (C): bin\QuickEventSearch.exe, its setup and uninstaller, qes.exe (command line) and the
rem tests, then copies what is released to dist, with the version (src\version.h) at the end of each name:
rem   dist\QuickEventSearch-<version>.exe             the program
rem   dist\QuickEventSearch-Setup-<version>.exe       installer with the program, the uninstaller and the guide inside
rem   dist\QuickEventSearch-Uninstall-<version>.exe   uninstaller (setup also puts it in the install folder)
rem   dist\QuickEventSearch-User-Guide-<version>.pdf  the user guide, when docs\QuickEventSearch-User-Guide.pdf exists
rem   dist\qes-<version>.exe                          the command line
rem The files of other versions are removed from dist (git keeps them). Setup installs the program under its plain
rem name (QuickEventSearch.exe), so shortcuts, the start entry and updates keep working from one version to the next.
rem Needs Visual Studio Build Tools with the C++ workload (cl.exe) and a Windows 10/11 SDK; found with vswhere.
rem   build-native.cmd        build
rem   build-native.cmd test   build and run the tests (engine, and setup: install, update, uninstall in a test folder)
setlocal
cd /d "%~dp0"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (echo Visual Studio Build Tools were not found ^(no vswhere.exe^). & exit /b 3)
set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (echo Visual Studio Build Tools with the C++ compiler were not found. & exit /b 3)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1 || exit /b 3

rem the version: #define QES_VERSION_SHORT L"0.1.0"
set "VER="
for /f "tokens=3" %%v in ('findstr /c:"define QES_VERSION_SHORT" src\version.h') do set "VER=%%v"
if not defined VER (echo The version was not found in src\version.h. & exit /b 1)
set "VER=%VER:~2,-1%"
echo QuickEventSearch %VER%

if not exist bin mkdir bin
if not exist obj mkdir obj
if not exist dist mkdir dist

rem /MT: the C runtime is linked in, so the program needs nothing installed.  /utf-8: the sources are UTF-8.
set "CFLAGS=/nologo /O2 /W3 /utf-8 /MT /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS /Foobj\"
set "LIBS=kernel32.lib user32.lib advapi32.lib shell32.lib ole32.lib wevtapi.lib version.lib"
set "CORE=src\util.c src\evt.c src\regex.c src\ranges.c src\store.c src\collect.c src\query.c src\crash.c src\errcodes.c"
set "APP=src\json.c src\settings.c src\dialogs.c src\timeline.c src\pdf.c src\report.c src\app.c"
set "SETUPLIBS=kernel32.lib user32.lib advapi32.lib shell32.lib ole32.lib gdi32.lib comctl32.lib version.lib wevtapi.lib"
set "GUIDE="
rem the guide is made again each build, so its version is this build's (1.8.4 shipped the 1.8.3 guide); without Edge
rem the PDF already in docs is kept
echo Building docs\QuickEventSearch-User-Guide.pdf ...
powershell -NoProfile -ExecutionPolicy Bypass -File docs\build-guide.ps1 || echo   (the guide was not made again: the one in docs is used)
if exist docs\QuickEventSearch-User-Guide.pdf set "GUIDE=/dGUIDE"

echo Building bin\qes.exe ...
rc /nologo /fo obj\qes.res src\qes.rc || (echo Build failed. & exit /b 1)
cl %CFLAGS% %CORE% src\cli.c obj\qes.res /Fe:bin\qes.exe /link %LIBS% || (echo Build failed. & exit /b 1)
echo Building bin\QuickEventSearch.exe ...
rc /nologo /fo obj\app.res src\app.rc || (echo Build failed. & exit /b 1)
cl %CFLAGS% %CORE% %APP% obj\app.res /Fe:bin\QuickEventSearch.exe /link /SUBSYSTEM:WINDOWS %LIBS% ^
   gdi32.lib comctl32.lib uxtheme.lib dwmapi.lib comdlg32.lib || (echo Build failed. & exit /b 1)
echo Building bin\QuickEventSearch-Uninstall.exe ...
rc /nologo /dUNINSTALLER /fo obj\uninstall.res setup\setup.rc || (echo Build failed. & exit /b 1)
cl %CFLAGS% /DUNINSTALLER setup\setup.c setup\engine.c obj\uninstall.res /Fe:bin\QuickEventSearch-Uninstall.exe /link /SUBSYSTEM:WINDOWS %SETUPLIBS% || (echo Build failed. & exit /b 1)
echo Building bin\QuickEventSearch-Setup.exe ...
if not defined GUIDE echo   (no docs\QuickEventSearch-User-Guide.pdf: the setup is built without the guide)
rc /nologo %GUIDE% /fo obj\setup.res setup\setup.rc || (echo Build failed. & exit /b 1)
cl %CFLAGS% setup\setup.c setup\engine.c obj\setup.res /Fe:bin\QuickEventSearch-Setup.exe /link /SUBSYSTEM:WINDOWS %SETUPLIBS% || (echo Build failed. & exit /b 1)
echo Building bin\qes-tests.exe and setup-tests.exe ...
cl %CFLAGS% /Isrc %CORE% tests\tests.c /Fe:bin\qes-tests.exe /link %LIBS% || (echo Build failed. & exit /b 1)
cl %CFLAGS% setup\engine.c tests\setup_tests.c /Fe:bin\setup-tests.exe /link %SETUPLIBS% || (echo Build failed. & exit /b 1)

del /q dist\QuickEventSearch-*.exe dist\QuickEventSearch-*.pdf dist\qes-*.exe 2>nul
copy /y bin\QuickEventSearch.exe "dist\QuickEventSearch-%VER%.exe" >nul
copy /y bin\QuickEventSearch-Setup.exe "dist\QuickEventSearch-Setup-%VER%.exe" >nul
copy /y bin\QuickEventSearch-Uninstall.exe "dist\QuickEventSearch-Uninstall-%VER%.exe" >nul
copy /y bin\qes.exe "dist\qes-%VER%.exe" >nul
if defined GUIDE copy /y docs\QuickEventSearch-User-Guide.pdf "dist\QuickEventSearch-User-Guide-%VER%.pdf" >nul
echo Built dist\QuickEventSearch-%VER%.exe, QuickEventSearch-Setup-%VER%.exe, QuickEventSearch-Uninstall-%VER%.exe and qes-%VER%.exe
if /i not "%~1"=="test" exit /b 0
bin\qes-tests.exe || exit /b 1
bin\setup-tests.exe bin\QuickEventSearch.exe || exit /b 1
