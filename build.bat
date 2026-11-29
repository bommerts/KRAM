@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1

mkdir obj 2>nul
mkdir obj\gui 2>nul

echo [1/4] Compiling KRAM core + CLI (kram.exe)...
cl /nologo /O2 /MT /std:c17 /utf-8 /arch:AVX2 /MP /W3 /D_CRT_SECURE_NO_WARNINGS /DLZMA_API_STATIC ^
   /Iinclude /Ivendor\blake3 /Ivendor\zlib /Ivendor\zstd /Ivendor\lzma\liblzma\api ^
   /Foobj\ /Fekram.exe ^
   csrc\*.c csrc\transforms\*.c csrc\neural\*.c csrc\formats\*.c ^
   /link vendor\lib\blake3.lib vendor\lib\zlib.lib vendor\lib\zstd.lib vendor\lib\lzma.lib
if errorlevel 1 exit /b 1

echo [2/4] Compiling Windows icon and DPI manifest resource...
rc /nologo /fo obj\gui\kram.res csrc\gui\kram.rc
if errorlevel 1 exit /b 1

echo [3/4] Compiling KRAM Win32 Desktop GUI (kramgui.exe)...
cl /nologo /O2 /MT /std:c17 /utf-8 /arch:AVX2 /MP /W3 /D_CRT_SECURE_NO_WARNINGS /DLZMA_API_STATIC ^
   /Iinclude /Ivendor\blake3 /Ivendor\zlib /Ivendor\zstd /Ivendor\lzma\liblzma\api ^
   /Foobj\gui\ /Fekramgui.exe ^
   csrc\archive.c csrc\backend.c csrc\dedup.c csrc\detector.c csrc\format.c csrc\rans.c csrc\util.c ^
   csrc\transforms\*.c csrc\neural\*.c csrc\formats\*.c ^
   csrc\gui\gui_main.c csrc\gui\gui_dialogs.c csrc\gui\gui_theme.c csrc\gui\gui_shell.c ^
   obj\gui\kram.res ^
   /link /SUBSYSTEM:WINDOWS ^
   vendor\lib\blake3.lib vendor\lib\zlib.lib vendor\lib\zstd.lib vendor\lib\lzma.lib ^
   user32.lib gdi32.lib comctl32.lib comdlg32.lib shell32.lib ole32.lib advapi32.lib
if errorlevel 1 exit /b 1

echo [4/4] Compiling Windows 11 Explorer Shell Extension (KramShellExt.dll)...
cl /nologo /O2 /MT /LD /std:c17 /utf-8 /W3 /D_CRT_SECURE_NO_WARNINGS ^
   /Foobj\gui\ /FeKramShellExt.dll ^
   csrc\gui\shell_ext.c ^
   /link /DEF:csrc\gui\shell_ext.def /IMPLIB:obj\gui\KramShellExt.lib ole32.lib shell32.lib shlwapi.lib uuid.lib
if errorlevel 1 exit /b 1

echo BUILT kram.exe + kramgui.exe + KramShellExt.dll OK!
