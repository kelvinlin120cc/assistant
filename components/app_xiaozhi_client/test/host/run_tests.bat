@echo off
REM Host-side unit tests for app_xiaozhi_client.
REM
REM Requires a host C compiler. This project has no MSVC or MinGW installed, so
REM the tests use `zig cc` (pip install ziglang), which ships a full libc and can
REM produce Windows executables with zero configuration.
REM
REM Usage:  run_tests.bat
REM Exit code 0 means every check passed.

setlocal
set HERE=%~dp0
REM Project root: host -> test -> app_xiaozhi_client -> components -> project.
set ROOT=%HERE%..\..\..\..
set COMP=%~dp0..\..
set OUT=%HERE%build
if not exist "%OUT%" mkdir "%OUT%"

REM Locate zig.exe from the ziglang pip package.
for /f "delims=" %%i in ('python -c "import ziglang,os;p=os.path.dirname(ziglang.__file__);print([os.path.join(r,'zig.exe') for r,d,f in os.walk(p) for x in f if x=='zig.exe'][0])"') do set ZIG=%%i
if not exist "%ZIG%" (
    echo ERROR: zig not found. Install it with: python -m pip install ziglang
    exit /b 1
)

echo Using compiler: %ZIG%

REM %HERE% ends with a backslash. Quoting it directly would end that argument
REM with \" , which the C runtime reads as an escaped quote: the quote never
REM closes and every following argument is swallowed, so zig reported
REM "no input files". The trailing dot on the -I keeps the quote unambiguous.
"%ZIG%" cc -std=c11 -O1 -Wall -Wextra ^
  -I "%COMP%\include" ^
  -I "%HERE%." ^
  -I "%ROOT%\managed_components\espressif__cjson\cJSON" ^
  "%HERE%test_ota_parse.c" ^
  "%COMP%\xiaozhi_ota_parse.c" ^
  "%ROOT%\managed_components\espressif__cjson\cJSON\cJSON.c" ^
  -o "%OUT%\test_ota_parse.exe"
if errorlevel 1 (
    echo BUILD FAILED
    exit /b 1
)

"%OUT%\test_ota_parse.exe"
exit /b %errorlevel%
