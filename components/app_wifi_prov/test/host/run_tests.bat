@echo off
REM Host-side unit tests for saved Wi-Fi credential lookup.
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
  -I "%HERE%." ^
  -I "%COMP%" ^
  "%HERE%test_saved_password.c" ^
  "%COMP%\app_wifi_prov_saved.c" ^
  -o "%OUT%\test_saved_password.exe"
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)

"%OUT%\test_saved_password.exe"
exit /b %errorlevel%
