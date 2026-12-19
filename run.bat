@echo off
setlocal
if not "%~2"=="" (
  echo Usage: run.bat [path-to-source-game-or-game-folder]
  exit /b 2
)
set "ROOT=%~dp0"
set "BUILD_DIR=%ROOT%build"
cmake -S "%ROOT%" -B "%BUILD_DIR%" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b %errorlevel%
cmake --build "%BUILD_DIR%" --config Release --parallel
if errorlevel 1 exit /b %errorlevel%
if exist "%BUILD_DIR%\Release\libresource.exe" (
  set "APP=%BUILD_DIR%\Release\libresource.exe"
) else (
  set "APP=%BUILD_DIR%\libresource.exe"
)
if "%~1"=="" (
  "%APP%" gui
) else (
  "%APP%" launch "%~1"
)
exit /b %errorlevel%
