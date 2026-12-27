@echo off
where py >nul 2>nul
if %errorlevel%==0 (
  py -3 "%~dp0installer.py" %*
) else (
  python "%~dp0installer.py" %*
)
