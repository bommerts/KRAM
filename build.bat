@echo off
if not defined VSCMD_VER (
    if exist "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" >nul
    ) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" >nul
    ) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" >nul
    ) else if exist "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
    ) else if exist "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" (
        call "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
    ) else (
        echo ERROR: Visual Studio x64 Build Tools ^(vcvars64.bat^) not found.
        exit /b 1
    )
    if errorlevel 1 exit /b 1
)

mkdir obj 2>nul
mkdir obj\gui 2>nul

echo [1/4] Compiling Windows icon and DPI manifest resources...
rc /nologo /fo obj\kram_cli.res csrc\gui\kram_cli.rc
if errorlevel 1 exit /b 1
rc /nologo /fo obj\gui\kram.res csrc\gui\kram.rc
if errorlevel 1 exit /b 1

echo [2/4] Compiling KRAM core + CLI (kram.exe)...
cl /nologo /O2 /MT /std:c17 /utf-8 /arch:AVX2 /MP /W3 /D_CRT_SECURE_NO_WARNINGS /DLZMA_API_STATIC ^
   /Iinclude /Ivendor\blake3 /Ivendor\zlib /Ivendor\zstd /Ivendor\lzma\liblzma\api ^
   /Foobj\ /Fekram.exe ^
   csrc\*.c csrc\transforms\*.c csrc\neural\*.c csrc\formats\*.c ^
   obj\kram_cli.res ^
   /link vendor\lib\blake3.lib vendor\lib\zlib.lib vendor\lib\zstd.lib vendor\lib\lzma.lib
if errorlevel 1 exit /b 1

echo [3/4] Compiling KRAM Win32 Desktop GUI (kramgui.exe)...
cl /nologo /O2 /MT /std:c17 /utf-8 /arch:AVX2 /MP /W3 /D_CRT_SECURE_NO_WARNINGS /DLZMA_API_STATIC ^
   /Iinclude /Ivendor\blake3 /Ivendor\zlib /Ivendor\zstd /Ivendor\lzma\liblzma\api ^
   /Foobj\gui\ /Fekramgui.exe ^
   csrc\archive.c csrc\backend.c csrc\dedup.c csrc\detector.c csrc\format.c csrc\rans.c csrc\util.c ^
   csrc\transforms\*.c csrc\neural\*.c csrc\formats\*.c ^
   csrc\gui\gui_main.c csrc\gui\gui_dialogs.c csrc\gui\gui_theme.c csrc\gui\gui_icons.c csrc\gui\gui_shell.c csrc\gui\gui_updater.c ^
   obj\gui\kram.res ^
   /link /SUBSYSTEM:WINDOWS ^
   vendor\lib\blake3.lib vendor\lib\zlib.lib vendor\lib\zstd.lib vendor\lib\lzma.lib ^
   user32.lib gdi32.lib msimg32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib advapi32.lib winhttp.lib
if errorlevel 1 exit /b 1

echo [4/4] Compiling Windows 11 Explorer Shell Extension (KramShellExt.dll)...
cl /nologo /O2 /MT /LD /std:c17 /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS ^
   /Foobj\gui\ /FeKramShellExt.dll ^
   csrc\gui\shell_ext.c ^
   /link /DEF:csrc\gui\shell_ext.def /IMPLIB:obj\gui\KramShellExt.lib ole32.lib shell32.lib shlwapi.lib uuid.lib advapi32.lib user32.lib gdi32.lib
if errorlevel 1 exit /b 1

echo BUILT kram.exe + kramgui.exe + KramShellExt.dll OK!
