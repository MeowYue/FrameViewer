@echo off
setlocal DisableDelayedExpansion
"%~dp0runtime\python.exe" -B -X utf8 "%~dp0tools\frameviewer_review.py" %*
exit /b %errorlevel%
