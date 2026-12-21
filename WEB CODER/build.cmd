@echo off
setlocal
set "ROOT=%~dp0"
cd /d "%ROOT%" || exit /b 1
set "VCVARS=%WEBCODER_VCVARS%"
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%SystemDrive%\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
if not defined VCVARS if exist "%VSWHERE%" (
  for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%I\VC\Auxiliary\Build\vcvars64.bat"
)
set "WV2=%ROOT%vendor\Microsoft.Web.WebView2.1.0.4191.47\build\native"

if not exist "%VCVARS%" (
  echo [FAIL] Set WEBCODER_VCVARS to the full path of vcvars64.bat.
  exit /b 2
)
if not exist "%WV2%\include\WebView2.h" (
  echo [FAIL] WebView2 SDK package not found.
  exit /b 3
)

call "%VCVARS%" >nul
if errorlevel 1 exit /b %errorlevel%

if not exist "%ROOT%build" mkdir "%ROOT%build"

rc /nologo /fo "%ROOT%build\WebCoder.res" "%ROOT%WebCoder.rc"
if errorlevel 1 exit /b %errorlevel%

cl /nologo /std:c++17 /EHsc /utf-8 /permissive- /W4 ^
  /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN ^
  /I"%WV2%\include" ^
  "%ROOT%WebCoder.cpp" ^
  "%ROOT%build\WebCoder.res" ^
  /Fe:"%ROOT%build\WebCoder.exe" ^
  /link /SUBSYSTEM:WINDOWS ^
  user32.lib gdi32.lib comctl32.lib shell32.lib ole32.lib oleaut32.lib ^
  dwmapi.lib ws2_32.lib advapi32.lib ^
  "%WV2%\x64\WebView2Loader.dll.lib"

if errorlevel 1 exit /b %errorlevel%

copy /Y "%WV2%\x64\WebView2Loader.dll" "%ROOT%build\WebView2Loader.dll" >nul
if errorlevel 1 exit /b %errorlevel%
echo [PASS] "%ROOT%build\WebCoder.exe"
exit /b 0
