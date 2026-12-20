@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
setlocal EnableExtensions
set "DIR=%~dp0"
if "%~1"=="" goto help
if /I "%~1"=="--help" goto help
if /I "%~1"=="-h" goto help
if /I "%~1"=="--version" goto version
if /I "%~1"=="-V" goto version
if /I "%~1"=="setup" goto setup
if /I "%~1"=="--setup" goto setup
if /I "%~1"=="monitor" goto console
if /I "%~1"=="console" goto console
if /I "%~1"=="server" goto server
"%DIR%mp-micropool-server.exe" %*
exit /b %ERRORLEVEL%

:help
echo TST Swap MicroPool - self-hosted solo mining for Swap (XWP)
echo.
echo Usage:
echo   tst-swap-micropool setup [--config PATH]
echo   tst-swap-micropool monitor [console options]
echo   tst-swap-micropool server [server options]
echo   tst-swap-micropool --config PATH [overrides]
echo   tst-swap-micropool --help
echo   tst-swap-micropool --version
echo.
echo The wizard writes JSON only; the monitor is read-only and quitting it
echo never stops the pool. Mainnet mode is explicit opt-in. See docs\.
exit /b 0

:version
echo tst-swap-micropool 0.1.0 (Early Access)
exit /b 0

:setup
shift
set "REST="
:setup_loop
if "%~1"=="" goto setup_run
set "REST=%REST% "%~1""
shift
goto setup_loop
:setup_run
"%DIR%mp-micropool-console.exe" setup %REST%
exit /b %ERRORLEVEL%

:console
shift
set "REST="
:console_loop
if "%~1"=="" goto console_run
set "REST=%REST% "%~1""
shift
goto console_loop
:console_run
"%DIR%mp-micropool-console.exe" %REST%
exit /b %ERRORLEVEL%

:server
shift
set "REST="
:server_loop
if "%~1"=="" goto server_run
set "REST=%REST% "%~1""
shift
goto server_loop
:server_run
"%DIR%mp-micropool-server.exe" %REST%
exit /b %ERRORLEVEL%
