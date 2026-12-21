# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 TST Swap MicroPool contributors
# Unified launch helper for tst-swap-micropool.cmd. Keeps the server as an
# owned child while the native Mocha console uses this same terminal.

[CmdletBinding()]
param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$LaunchArguments
)

$ErrorActionPreference = 'Stop'
$Dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$Server = Join-Path $Dir 'mp-micropool-server.exe'
$Console = Join-Path $Dir 'mp-micropool-console.exe'

function Show-LaunchHelp {
    @"
TST Swap MicroPool unified launch

Usage:
  tst-swap-micropool.cmd launch [--config PATH] [--snapshot PATH] [--log PATH]
      [-- console options]

The launcher starts mp-micropool-server.exe as an owned child, appends its raw
stdout/stderr to the diagnostic log, waits for the telemetry snapshot, then
runs the native Mocha console in this terminal. When the console exits or the
terminal closes, the launcher sends a graceful stop to its server child.

Defaults:
  --config    micropool-config.json
  --snapshot  telemetry_snapshot_path from the config, else
              micropool-telemetry.json beside the config
  --log       server.log beside the config

Remaining options are passed to the standalone Mocha monitor.
"@
}

function Show-LogTail([string]$Path) {
    if ($Path -and (Test-Path -LiteralPath $Path)) {
        Write-Host '---- last 20 lines of ' -NoNewline
        Write-Host $Path -NoNewline
        Write-Host ' ----'
        Get-Content -LiteralPath $Path -Tail 20 | ForEach-Object { Write-Host $_ }
        Write-Host '--------------------------------'
    }
}

$Config = Join-Path $Dir 'micropool-config.json'
$Snapshot = ''
$LogPath = ''
$ConsoleArguments = @()
$Index = 0
while ($Index -lt $LaunchArguments.Count) {
    switch -CaseSensitive ($LaunchArguments[$Index]) {
        '--config' {
            if ($Index + 1 -ge $LaunchArguments.Count) { throw 'launch error: missing value for --config' }
            $Config = $LaunchArguments[$Index + 1]
            $Index += 2
        }
        '--snapshot' {
            if ($Index + 1 -ge $LaunchArguments.Count) { throw 'launch error: missing value for --snapshot' }
            $Snapshot = $LaunchArguments[$Index + 1]
            $Index += 2
        }
        '--log' {
            if ($Index + 1 -ge $LaunchArguments.Count) { throw 'launch error: missing value for --log' }
            $LogPath = $LaunchArguments[$Index + 1]
            $Index += 2
        }
        '--help' {
            Show-LaunchHelp
            exit 0
        }
        '-h' {
            Show-LaunchHelp
            exit 0
        }
        '--' {
            $Index++
            if ($Index -lt $LaunchArguments.Count) {
                $ConsoleArguments = @($LaunchArguments[$Index..($LaunchArguments.Count - 1)])
            }
            $Index = $LaunchArguments.Count
        }
        default {
            $ConsoleArguments = @($LaunchArguments[$Index..($LaunchArguments.Count - 1)])
            $Index = $LaunchArguments.Count
        }
    }
}

if (-not (Test-Path -LiteralPath $Config -PathType Leaf)) {
    Write-Error "launch error: configuration is missing: $Config"
    exit 1
}
$Config = [System.IO.Path]::GetFullPath($Config)
$ConfigDir = Split-Path -Parent $Config

if (-not $Snapshot) {
    try {
        $ConfigObject = Get-Content -LiteralPath $Config -Raw | ConvertFrom-Json
        if ($ConfigObject.telemetry_snapshot_path) {
            $Snapshot = [string]$ConfigObject.telemetry_snapshot_path
        }
    } catch {
        $Snapshot = ''
    }
    if (-not $Snapshot) {
        $Snapshot = Join-Path $ConfigDir 'micropool-telemetry.json'
    }
}
if ($Snapshot -and -not [System.IO.Path]::IsPathRooted($Snapshot)) {
    $Snapshot = Join-Path $ConfigDir $Snapshot
}
$Snapshot = [System.IO.Path]::GetFullPath($Snapshot)
if (-not $LogPath) {
    $LogPath = Join-Path $ConfigDir 'server.log'
} elseif (-not [System.IO.Path]::IsPathRooted($LogPath)) {
    $LogPath = Join-Path $ConfigDir $LogPath
}
$LogPath = [System.IO.Path]::GetFullPath($LogPath)
$LogDir = Split-Path -Parent $LogPath
if ($LogDir -and -not (Test-Path -LiteralPath $LogDir)) {
    New-Item -ItemType Directory -Path $LogDir -Force | Out-Null
}

if (-not (Test-Path -LiteralPath $Server -PathType Leaf)) {
    Write-Error "launch error: server executable is missing: $Server"
    exit 1
}
if (-not (Test-Path -LiteralPath $Console -PathType Leaf)) {
    Write-Error "launch error: console executable is missing: $Console"
    exit 1
}

try {
    $stamp = [DateTime]::UtcNow.ToString('yyyy-MM-ddTHH:mm:ssZ')
    Add-Content -LiteralPath $LogPath -Encoding UTF8 -Value "`n[$stamp] TST Swap MicroPool launch: $Config"
} catch {
    Write-Error "launch error: diagnostic log is not writable: $LogPath"
    exit 1
}

if (-not ('MicropoolConsoleControl' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class MicropoolConsoleControl
{
    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool SetConsoleCtrlHandler(IntPtr handler, bool add);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool GenerateConsoleCtrlEvent(uint controlEvent, uint processGroupId);
}
'@
}

$inner = '""{0}" --config "{1}" --telemetry-snapshot "{2}" >> "{3}" 2>&1"' -f `
    $Server, $Config, $Snapshot, $LogPath
$startInfo = New-Object System.Diagnostics.ProcessStartInfo
$startInfo.FileName = $env:ComSpec
$startInfo.Arguments = '/d /s /c ' + $inner
$startInfo.UseShellExecute = $false
$startInfo.CreateNoWindow = $false
$startInfo.WorkingDirectory = $Dir
$ServerProcess = [System.Diagnostics.Process]::Start($startInfo)

function Stop-OwnedServer {
    if ($null -eq $ServerProcess) { return }
    if (-not $ServerProcess.HasExited) {
        # The server shares this console. A null Ctrl+C handler lets this
        # launcher ignore the broadcast while the server performs its normal
        # graceful shutdown.
        [MicropoolConsoleControl]::SetConsoleCtrlHandler([IntPtr]::Zero, $true) | Out-Null
        try {
            [MicropoolConsoleControl]::GenerateConsoleCtrlEvent(0, 0) | Out-Null
            if (-not $ServerProcess.WaitForExit(25000)) {
                Write-Warning 'launch warning: server did not stop after the graceful signal'
                try { $ServerProcess.Kill() } catch {}
                $ServerProcess.WaitForExit(5000) | Out-Null
            }
        } finally {
            [MicropoolConsoleControl]::SetConsoleCtrlHandler([IntPtr]::Zero, $false) | Out-Null
        }
    }
}

$ConsoleRc = 1
try {
    $Deadline = (Get-Date).AddSeconds(15)
    $Ready = $false
    while ((Get-Date) -lt $Deadline) {
        if ($ServerProcess.HasExited) { break }
        if (Test-Path -LiteralPath $Snapshot -PathType Leaf) {
            try {
                $raw = Get-Content -LiteralPath $Snapshot -Raw
                if ($raw -match '"process_active"\s*:\s*true') {
                    $Ready = $true
                    break
                }
            } catch {
            }
        }
        Start-Sleep -Milliseconds 100
    }
    if (-not $Ready) {
        $ServerRc = $null
        if ($ServerProcess.HasExited) {
            $ServerProcess.WaitForExit()
            $ServerRc = $ServerProcess.ExitCode
        } else {
            Stop-OwnedServer
        }
        if ($null -ne $ServerRc) {
            Write-Error "launch error: server exited before the console started (code $ServerRc)."
        } else {
            Write-Error 'launch error: server did not become ready within 15 seconds.'
        }
        Show-LogTail $LogPath
        exit 1
    }

    & $Console --snapshot $Snapshot @ConsoleArguments
    $ConsoleRc = $LASTEXITCODE
} finally {
    Stop-OwnedServer
}

exit $ConsoleRc
