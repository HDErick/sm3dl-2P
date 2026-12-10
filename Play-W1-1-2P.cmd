@echo off
setlocal DisableDelayedExpansion
set "BUILD=%~dp0build\windows"
set "DATA=%~1"
if not defined DATA set "DATA=%SM3DL_DATA%"
if not defined DATA if exist "%BUILD%\coop-data.txt" set /p "DATA=" < "%BUILD%\coop-data.txt"
if not exist "%BUILD%\sm3dl.exe" (
    echo Build the Windows port with tools\build_windows.py first.
    pause
    exit /b 1
)
if not defined DATA goto missing_data
if not exist "%DATA%\romfs.bin" goto missing_data
if not exist "%DATA%\code.bin" goto missing_data
if not exist "%DATA%\exheader.bin" goto missing_data

set "RUNROOT=%BUILD%\coop-w1-1"
if not exist "%RUNROOT%" mkdir "%RUNROOT%" || exit /b 1
:test_run
set "RUN=%RUNROOT%\run-%RANDOM%-%RANDOM%"
if exist "%RUN%" goto test_run
mkdir "%RUN%" || exit /b 1
rem Start from a copy of the solo save (build\windows\play), else the test save. The copy keeps
rem the solo save itself unchanged by co-op sessions.
set "SAVE="
if exist "%BUILD%\play\save\GameData.bin" (set "SAVE=%BUILD%\play\save") else if exist "%BUILD%\course-test\save\GameData.bin" set "SAVE=%BUILD%\course-test\save"
if defined SAVE (
    xcopy "%SAVE%" "%RUN%\save\" /E /I /Y /Q >nul
    if errorlevel 1 exit /b 1
)
set "MSR_COOP_W1_1=1"
set "MSR_RENDERER=vulkan"
set "MSR_INPUT="
set "MSR_SECONDS="
pushd "%BUILD%"
"%BUILD%\sm3dl.exe" "%DATA%" "%RUN%"
set "RESULT=%ERRORLEVEL%"
popd
if not "%RESULT%"=="0" pause
exit /b %RESULT%

:missing_data
echo Usage: Play-W1-1-2P.cmd "path to extracted game files"
pause
exit /b 1
