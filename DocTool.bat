@echo off
setlocal EnableExtensions DisableDelayedExpansion
set "ENTRY_POINT=%~dp0Tools\DocTool"
set "VENV_PYTHON=%~dp0.venv\Scripts\python.exe"
if exist "%VENV_PYTHON%" goto venv
where py >nul 2>&1
if not errorlevel 1 goto launcher
where python >nul 2>&1
if errorlevel 1 (
  echo Install Python 3.10 or newer, then rerun DocTool. 1>&2
  exit /b 1
)
python "%ENTRY_POINT%" %*
exit /b %ERRORLEVEL%

:launcher
py -3 "%ENTRY_POINT%" %*
exit /b %ERRORLEVEL%

:venv
"%VENV_PYTHON%" "%ENTRY_POINT%" %*
exit /b %ERRORLEVEL%
