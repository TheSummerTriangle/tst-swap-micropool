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
if /I "%~1"=="launch" goto launch
if /I "%~1"=="start" goto launch
if /I "%~1"=="monitor" goto console
if /I "%~1"=="console" goto console
if /I "%~1"=="server" goto server
"%DIR%mp-micropool-server.exe" %*
exit /b %ERRORLEVEL%

:help
echo TST Swap MicroPool - self-hosted solo mining for Swap (XWP)
echo.
echo Usage:
echo   tst-swap-micropool launch [--config PATH] [--snapshot PATH] [--log PATH] [console options]
echo   tst-swap-micropool setup [--config PATH]
echo   tst-swap-micropool monitor [console options]
echo   tst-swap-micropool server [server options]
echo   tst-swap-micropool --config PATH [overrides]
echo   tst-swap-micropool --help
echo   tst-swap-micropool --version
echo.
echo launch starts the server as an owned child and shows its native Mocha
echo console in this same terminal. Server output goes to the diagnostic log.
echo Closing this terminal stops the owned server gracefully.
echo.
echo The wizard writes JSON only; the standalone monitor is read-only and
echo quitting it never stops the pool. Mainnet mode is explicit opt-in.
exit /b 0

:version
echo tst-swap-micropool 0.1.0-early-access
exit /b 0

:launch
shift
if /I "%~1"=="--help" goto launch_help
if /I "%~1"=="-h" goto launch_help
set "REST="
:launch_loop
if "%~1"=="" goto launch_run
set "REST=%REST% "%~1""
shift
goto launch_loop
:launch_run
powershell.exe -NoLogo -NoProfile -ExecutionPolicy Bypass -File "%DIR%tst-swap-micropool-launch.ps1" %REST%
exit /b %ERRORLEVEL%

:launch_help
echo TST Swap MicroPool unified launch
echo.
echo Usage:
echo   tst-swap-micropool launch [--config PATH] [--snapshot PATH] [--log PATH] [console options]
echo.
echo Starts the server as an owned child, sends raw server output to the
echo diagnostic log, and runs the native Mocha console in this terminal.
echo Closing the terminal or quitting the integrated console stops the pool.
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
