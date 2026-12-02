@echo off
setlocal DisableDelayedExpansion
"%~dp0runtime\python.exe" -B -X utf8 -u "%~dp0exchange\server.py" %*
exit /b %errorlevel%
