@echo off
setlocal
if "%~1"=="" (
  echo Usage: run.bat ^<path-to-source-game-or-game-folder^>
  echo Example: run.bat "C:\Program Files (x86)\Steam\steamapps\common\Half-Life 2"
  exit /b 2
)
set "ROOT=%~dp0"
set "BUILD_DIR=%ROOT%build"
cmake -S "%ROOT%" -B "%BUILD_DIR%" -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b %errorlevel%
cmake --build "%BUILD_DIR%" --config Release --parallel
if errorlevel 1 exit /b %errorlevel%
if exist "%BUILD_DIR%\Release\libresource.exe" (
  "%BUILD_DIR%\Release\libresource.exe" launch "%~1"
) else (
  "%BUILD_DIR%\libresource.exe" launch "%~1"
)
exit /b %errorlevel%
