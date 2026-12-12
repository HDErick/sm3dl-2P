@echo off
setlocal DisableDelayedExpansion
set "MSR_COOP_FINAL_TEST=crown"
call "%~dp0Play-W1-1-2P.cmd" %*
exit /b %ERRORLEVEL%
