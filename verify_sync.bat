@echo off
REM Check that the current local branch of this project is identical to its
REM GitHub upstream before making any edits. Read-only: never stashes, pulls,
REM rebases, resets or pushes. Exit 0 only when the working tree is clean and
REM local HEAD == upstream tracking ref == actual GitHub branch HEAD.

setlocal enabledelayedexpansion
set "HERE=%~dp0"
if "%HERE:~-1%"=="\" set "HERE=%HERE:~0,-1%"

set "BRANCH="
for /f "delims=" %%B in ('git -C "%HERE%" branch --show-current') do set "BRANCH=%%B"
if not defined BRANCH (
    echo SYNC FAIL: detached HEAD
    exit /b 1
)

set "UPSTREAM="
for /f "delims=" %%U in ('git -C "%HERE%" rev-parse --abbrev-ref "@{u}" 2^>nul') do set "UPSTREAM=%%U"
if not defined UPSTREAM (
    echo SYNC FAIL: branch %BRANCH% has no upstream tracking branch
    exit /b 1
)

echo Branch:   %BRANCH%
echo Upstream: %UPSTREAM%
git -C "%HERE%" remote -v | findstr /c:"origin" | findstr /c:"(push)"

echo Checking working tree...
git -C "%HERE%" diff --quiet
if errorlevel 1 goto :dirty
git -C "%HERE%" diff --cached --quiet
if errorlevel 1 goto :dirty
set "DIRTY="
for /f "delims=" %%F in ('git -C "%HERE%" ls-files --others --exclude-standard') do set "DIRTY=1"
if defined DIRTY goto :dirty
goto :clean

:dirty
echo SYNC FAIL: uncommitted changes present:
git -C "%HERE%" status --short
exit /b 1

:clean

echo Fetching origin...
git -C "%HERE%" fetch origin --prune
if errorlevel 1 (
    echo SYNC FAIL: git fetch failed
    exit /b 1
)

echo GitHub heads:
git -C "%HERE%" ls-remote --heads origin

set "AHEAD="
set "BEHIND="
for /f "tokens=1,2" %%A in ('git -C "%HERE%" rev-list --left-right --count HEAD...@{u}') do (
    set "AHEAD=%%A"
    set "BEHIND=%%B"
)
if not defined AHEAD (
    echo SYNC FAIL: could not compute ahead/behind
    exit /b 1
)

set "LOCAL_SHA="
for /f "delims=" %%S in ('git -C "%HERE%" rev-parse HEAD') do set "LOCAL_SHA=%%S"
set "TRACK_SHA="
for /f "delims=" %%S in ('git -C "%HERE%" rev-parse "%UPSTREAM%"') do set "TRACK_SHA=%%S"
set "REMOTE_SHA="
for /f "tokens=1" %%S in ('git -C "%HERE%" ls-remote --heads origin "%BRANCH%"') do set "REMOTE_SHA=%%S"

echo Local:    %LOCAL_SHA%
echo Tracking: %TRACK_SHA%
echo GitHub:   %REMOTE_SHA%
echo Ahead/Behind: %AHEAD%/%BEHIND%

if not "%AHEAD%"=="0" if not "%BEHIND%"=="0" (
    echo SYNC FAIL: diverged from %UPSTREAM%; do not edit before resolving
    exit /b 1
)
if not "%AHEAD%"=="0" (
    echo SYNC FAIL: %AHEAD% local commit^(s^) not pushed; push or resolve before editing
    exit /b 1
)
if not "%BEHIND%"=="0" (
    echo SYNC FAIL: %BEHIND% remote commit^(s^) not merged; run git pull --ff-only before editing
    exit /b 1
)
if not "%LOCAL_SHA%"=="%TRACK_SHA%" (
    echo SYNC FAIL: local HEAD differs from %UPSTREAM%
    exit /b 1
)
if not "%REMOTE_SHA%"=="%LOCAL_SHA%" (
    echo SYNC FAIL: GitHub %BRANCH% differs from local HEAD
    exit /b 1
)

echo SYNC OK: %BRANCH% == %UPSTREAM% == GitHub (%LOCAL_SHA%)
exit /b 0
