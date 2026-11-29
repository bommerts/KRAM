@echo off
setlocal
cd /d "%~dp0\..\.."

if not exist kram.exe (
    call build.bat
    if errorlevel 1 exit /b 1
)
if not exist kramgui.exe (
    call build.bat
    if errorlevel 1 exit /b 1
)
if not exist KramShellExt.dll (
    call build.bat
    if errorlevel 1 exit /b 1
)

set "ISCC="
if exist "C:\Program Files (x86)\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
if not defined ISCC if exist "C:\Program Files\Inno Setup 6\ISCC.exe" set "ISCC=C:\Program Files\Inno Setup 6\ISCC.exe"
if not defined ISCC (
    for /f "delims=" %%I in ('where iscc.exe 2^>nul') do set "ISCC=%%I"
)

if not defined ISCC (
    echo ERROR: Inno Setup 6 ^(ISCC.exe^) not found. Install Inno Setup 6 and retry.
    exit /b 1
)

mkdir dist 2>nul
echo Compiling Windows x64 Installer via Inno Setup...
"%ISCC%" /Q "packaging\windows\kram.iss"
if errorlevel 1 exit /b 1

echo BUILT dist\KRAM-Setup-1.0.0-x64.exe OK!
endlocal
