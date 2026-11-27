@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1

mkdir obj 2>nul

cl /nologo /O2 /MT /std:c17 /arch:AVX2 /MP /W3 /D_CRT_SECURE_NO_WARNINGS /DLZMA_API_STATIC ^
   /Iinclude /Ivendor\blake3 /Ivendor\zlib /Ivendor\zstd /Ivendor\lzma\liblzma\api ^
   /Foobj\ /Fekram.exe ^
   csrc\*.c csrc\transforms\*.c csrc\neural\*.c csrc\formats\*.c ^
   /link vendor\lib\blake3.lib vendor\lib\zlib.lib vendor\lib\zstd.lib vendor\lib\lzma.lib
if errorlevel 1 exit /b 1

echo BUILT kram.exe OK!
