@echo off
setlocal enabledelayedexpansion

set "SCRIPT_DIR=%~dp0"
for %%I in ("%SCRIPT_DIR%..") do set "ROOT=%%~fI"

set "BASE="
for /f "usebackq tokens=* delims= " %%A in ("%ROOT%\VERSION") do (
    if not defined BASE set "BASE=%%A"
)
set "BASE=%BASE: =%"

for /f "tokens=1,2 delims=." %%A in ("%BASE%") do (
    set "MAJOR=%%A"
    set "MINOR=%%B"
)
set /a "REM=MINOR %% 2"
if !REM! equ 0 (
    set /a "DEV_MINOR=MINOR + 1"
) else (
    set "DEV_MINOR=!MINOR!"
)

set "VERSION=%BASE%"
set "COMMIT="

if exist "%ROOT%\.git" (
    for /f "delims=" %%A in ('git -C "%ROOT%" rev-parse --verify HEAD 2^>nul') do set "COMMIT=%%A"
)

if defined COMMIT (
    set "SHORT=!COMMIT!"
    for /f "delims=" %%A in ('git -C "%ROOT%" rev-parse --short HEAD 2^>nul') do set "SHORT=%%A"

    set "COMMIT_DATE="
    for /f "delims=" %%A in ('git -C "%ROOT%" show -s "--format=%%cs" HEAD 2^>nul') do set "COMMIT_DATE=%%A"
    if defined COMMIT_DATE set "COMMIT_DATE=!COMMIT_DATE:-=!"

    set "DIRTY="
    git -C "%ROOT%" diff --quiet HEAD -- 2>nul
    if errorlevel 1 set "DIRTY=-dirty"

    set "IS_RELEASE=0"
    for /f "delims=" %%A in ('git -C "%ROOT%" tag --points-at HEAD "v%BASE%" 2^>nul') do (
        if "%%A"=="v%BASE%" set "IS_RELEASE=1"
    )
    if "!IS_RELEASE!"=="0" (
        git -C "%ROOT%" rev-parse --verify -q HEAD~1 >nul 2>&1
        if not errorlevel 1 (
            git -C "%ROOT%" diff "--diff-filter=M" --quiet HEAD~1 HEAD -- VERSION 2>nul
            if errorlevel 1 set "IS_RELEASE=1"
        )
    )

    if "!IS_RELEASE!"=="1" (
        set "VERSION=%BASE%!DIRTY!"
    ) else if defined COMMIT_DATE (
        set "VERSION=%MAJOR%.!DEV_MINOR!.!COMMIT_DATE!+g!SHORT!!DIRTY!"
    ) else (
        set "VERSION=%MAJOR%.!DEV_MINOR!.0+g!SHORT!!DIRTY!"
    )
) else if exist "%ROOT%\bazel\archive_info" (
    set "ARCHIVE_COMMIT="
    set "ARCHIVE_SHORT="
    set "ARCHIVE_DATE="
    set "ARCHIVE_REFS="
    for /f "usebackq tokens=1,* delims==" %%A in ("%ROOT%\bazel\archive_info") do (
        if "%%A"=="commit" set "ARCHIVE_COMMIT=%%B"
        if "%%A"=="short" set "ARCHIVE_SHORT=%%B"
        if "%%A"=="date" set "ARCHIVE_DATE=%%B"
        if "%%A"=="refs" set "ARCHIVE_REFS=%%B"
    )
    if defined ARCHIVE_COMMIT (
        if not "!ARCHIVE_COMMIT:~0,8!"=="$Format:" (
            set "COMMIT=!ARCHIVE_COMMIT!"
            if defined ARCHIVE_DATE set "ARCHIVE_DATE=!ARCHIVE_DATE:-=!"
            set "CHECK_REFS=, !ARCHIVE_REFS!,"
            if "!CHECK_REFS:, tag: v%BASE%,=!"=="!CHECK_REFS!" (
                if defined ARCHIVE_DATE (
                    set "VERSION=%MAJOR%.!DEV_MINOR!.!ARCHIVE_DATE!+g!ARCHIVE_SHORT!"
                ) else (
                    set "VERSION=%MAJOR%.!DEV_MINOR!.0+g!ARCHIVE_SHORT!"
                )
            ) else (
                set "VERSION=%BASE%"
            )
        )
    )
)

echo STABLE_CLICE_VERSION !VERSION!
echo STABLE_CLICE_COMMIT !COMMIT!
exit /b 0
