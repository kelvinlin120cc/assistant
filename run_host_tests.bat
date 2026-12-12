@echo off
REM Run every host-side unit test in this project.
REM
REM Host tests cover the pure logic that cannot be exercised on the device
REM without hardware: OTA JSON contract mapping and audio frame geometry.
REM They compile the same source files the firmware builds, so a pass here is
REM real evidence rather than a re-implementation check.
REM
REM Requires zig cc as the host compiler (see run_tests.bat in each test dir
REM for why). Install it with: python -m pip install ziglang

setlocal enabledelayedexpansion
set HERE=%~dp0
set FAILED=0

for /d %%D in ("%HERE%components\*") do (
    if exist "%%D\test\host\run_tests.bat" (
        echo.
        echo ================================================
        echo  %%D
        echo ================================================
        call "%%D\test\host\run_tests.bat"
        if !errorlevel! neq 0 set FAILED=1
    )
)

echo.
if %FAILED%==0 (
    echo ALL HOST TESTS PASSED
    exit /b 0
) else (
    echo SOME HOST TESTS FAILED
    exit /b 1
)
