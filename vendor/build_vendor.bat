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

mkdir vendor\lib 2>nul

echo [1/4] Building vendor/lib/blake3.lib ...
mkdir vendor\obj\blake3 2>nul
cl /nologo /c /O2 /MT /MP /DBLAKE3_NO_AVX512 /DBLAKE3_NO_AVX2 /DBLAKE3_NO_SSE41 /DBLAKE3_NO_SSE2 /Fovendor\obj\blake3\ vendor\blake3\blake3.c vendor\blake3\blake3_dispatch.c vendor\blake3\blake3_portable.c
if errorlevel 1 exit /b 1
lib /nologo /OUT:vendor\lib\blake3.lib vendor\obj\blake3\*.obj
if errorlevel 1 exit /b 1

echo [2/4] Building vendor/lib/zlib.lib ...
mkdir vendor\obj\zlib 2>nul
cl /nologo /c /O2 /MT /MP /W0 /D_CRT_SECURE_NO_WARNINGS /Fovendor\obj\zlib\ vendor\zlib\adler32.c vendor\zlib\compress.c vendor\zlib\crc32.c vendor\zlib\deflate.c vendor\zlib\infback.c vendor\zlib\inffast.c vendor\zlib\inflate.c vendor\zlib\inftrees.c vendor\zlib\trees.c vendor\zlib\uncompr.c vendor\zlib\zutil.c
if errorlevel 1 exit /b 1
lib /nologo /OUT:vendor\lib\zlib.lib vendor\obj\zlib\*.obj
if errorlevel 1 exit /b 1

echo [3/4] Building vendor/lib/zstd.lib ...
mkdir vendor\obj\zstd 2>nul
cl /nologo /c /O2 /MT /MP /W0 /DZSTD_MULTITHREAD /DXXH_NAMESPACE=ZSTD_ /Ivendor\zstd /Ivendor\zstd\common /Fovendor\obj\zstd\ vendor\zstd\common\*.c vendor\zstd\compress\*.c vendor\zstd\decompress\*.c
if errorlevel 1 exit /b 1
lib /nologo /OUT:vendor\lib\zstd.lib vendor\obj\zstd\*.obj
if errorlevel 1 exit /b 1

echo [4/4] Building vendor/lib/lzma.lib ...
mkdir vendor\obj\lzma 2>nul
del /q vendor\lzma\liblzma\check\crc32_small.c vendor\lzma\liblzma\check\crc64_small.c vendor\lzma\liblzma\check\crc_clmul_consts_gen.c vendor\lzma\liblzma\check\*tablegen.c vendor\lzma\liblzma\lzma\*tablegen.c vendor\lzma\liblzma\rangecoder\*tablegen.c 2>nul
cl /nologo /c /O2 /MT /MP /W0 /DNDEBUG /DHAVE_CONFIG_H=1 /DLZMA_API_STATIC /DLZMA_SYS_ENABLE_THREADS=1 /Ivendor\lzma /Ivendor\lzma\liblzma\api /Ivendor\lzma\liblzma\common /Ivendor\lzma\liblzma\lzma /Ivendor\lzma\liblzma\lz /Ivendor\lzma\liblzma\check /Ivendor\lzma\liblzma\delta /Ivendor\lzma\liblzma\rangecoder /Ivendor\lzma\liblzma\simple /Ivendor\lzma\common /Fovendor\obj\lzma\ vendor\lzma\liblzma\common\*.c vendor\lzma\liblzma\lzma\*.c vendor\lzma\liblzma\lz\*.c vendor\lzma\liblzma\check\*.c vendor\lzma\liblzma\delta\*.c vendor\lzma\liblzma\rangecoder\*.c vendor\lzma\liblzma\simple\*.c vendor\lzma\common\tuklib_cpucores.c vendor\lzma\common\tuklib_physmem.c
if errorlevel 1 exit /b 1
lib /nologo /OUT:vendor\lib\lzma.lib vendor\obj\lzma\*.obj
if errorlevel 1 exit /b 1

echo ALL 4 PURE C VENDOR LIBS BUILT OK!
