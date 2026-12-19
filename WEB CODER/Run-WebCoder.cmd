@echo off
setlocal
set "ROOT=%~dp0"
if not exist "%ROOT%build\WebCoder.exe" (
  call "%ROOT%build.cmd"
  if errorlevel 1 exit /b %errorlevel%
)
start "" "%ROOT%build\WebCoder.exe"
