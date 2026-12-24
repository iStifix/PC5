@echo off
setlocal DisableDelayedExpansion
rem SPDX-License-Identifier: GPL-3.0-or-later
if not defined PC5_WSL_DISTRO set "PC5_WSL_DISTRO=Ubuntu-24.04"
where.exe wsl.exe >nul 2>&1
if errorlevel 1 goto missing
rem Some versions of wsl.exe interpret literal quotes in the distribution name.
set PC5_WSL_DISTRO | findstr.exe /i /r /x /c:"PC5_WSL_DISTRO=[a-z0-9_][a-z0-9._-]*" >nul
if errorlevel 1 goto missing
wsl.exe --distribution %PC5_WSL_DISTRO% --exec /bin/true
if not "%ERRORLEVEL%"=="0" goto missing
set "WSLENV=CI:GITHUB_ACTIONS:PC5_LOSSLESS_DLL:PC5_BUILD_DIR:PC5_RELEASE:%WSLENV%"
wsl.exe --distribution %PC5_WSL_DISTRO% --cd "%~dp0." --exec /bin/bash ./build-pc5.sh %*
set "rc=%ERRORLEVEL%"
goto finish

:missing
echo PC5 needs WSL 2 with Ubuntu 24.04. In an administrator terminal run
echo   wsl --install -d Ubuntu-24.04
echo Open Ubuntu once to finish setup, then start this launcher again.
echo For an existing distribution set PC5_WSL_DISTRO to its installed name.
set "rc=2"

:finish
if not "%rc%"=="0" echo PC5 stopped with exit code %rc%. Check the message above.
if "%~1"=="" pause
exit /b %rc%
