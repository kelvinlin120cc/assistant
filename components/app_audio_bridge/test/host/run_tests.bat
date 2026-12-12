@echo off
REM Host-side unit tests for app_audio_bridge frame geometry.
REM
REM The Opus codec and sample-rate converters ship as prebuilt xtensa/riscv
REM static libraries with no host build, so they cannot be linked here. What is
REM tested is the pure arithmetic around them: sample counts per frame, byte
REM lengths, and conversion-factor neutrality.
REM
REM Requires zig cc (python -m pip install ziglang) as the host compiler.

setlocal
set HERE=%~dp0
set COMP=%~dp0..\..
set OUT=%HERE%build
if not exist "%OUT%" mkdir "%OUT%"

for /f "delims=" %%i in ('python -c "import ziglang,os;p=os.path.dirname(ziglang.__file__);print([os.path.join(r,'zig.exe') for r,d,f in os.walk(p) for x in f if x=='zig.exe'][0])"') do set ZIG=%%i
if not exist "%ZIG%" (
    echo ERROR: zig not found. Install it with: python -m pip install ziglang
    exit /b 1
)

"%ZIG%" cc -std=c11 -O1 -Wall -Wextra ^
  -I "%COMP%\include" ^
  "%HERE%test_audio_geometry.c" ^
  "%COMP%\audio_geometry.c" ^
  -o "%OUT%\test_audio_geometry.exe"
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)

"%OUT%\test_audio_geometry.exe"
exit /b %errorlevel%
