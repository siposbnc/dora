<#
.SYNOPSIS
  The same memory measurement as bench-memory.ps1, for File Explorer. Each folder opens with
  `explorer /separate`, which puts the window in its own explorer.exe process (the desktop and
  taskbar stay in the shell's process and are not counted or touched). Only processes this script
  started are measured and closed.

.EXAMPLE
  ./tools/bench-memory-explorer.ps1
#>
param(
    [string] $Corpus = 'D:\Dev\dora-corpus',
    [int] $Runs = 3,
    [int] $SettleSeconds = 4
)
$ErrorActionPreference = 'Stop'

$empty = Join-Path $Corpus 'empty'
New-Item -ItemType Directory -Force $empty | Out-Null
$cases = @(
    @{ Name = 'Empty folder'; Path = $empty },
    @{ Name = '1,000 files'; Path = Join-Path $Corpus 'flat-1k' },
    @{ Name = '10,000 files'; Path = Join-Path $Corpus 'flat-10k' },
    @{ Name = '100,000 files'; Path = Join-Path $Corpus 'flat-100k' }
) | Where-Object { Test-Path $_.Path }

function Get-PrivateWs([int] $processId) {
    $c = Get-CimInstance Win32_PerfFormattedData_PerfProc_Process -Filter "IDProcess = $processId" -ErrorAction SilentlyContinue
    if ($c) { [double]$c.WorkingSetPrivate / 1MB } else { [double]::NaN }
}

# Starts a separate Explorer process on $path; returns it once its window is up.
function Start-SeparateExplorer([string] $path) {
    $before = @(Get-Process explorer | ForEach-Object Id)
    Start-Process explorer.exe -ArgumentList "/separate,`"$path`""
    $deadline = (Get-Date).AddSeconds(30)
    while ((Get-Date) -lt $deadline) {
        $p = Get-Process explorer | Where-Object { $before -notcontains $_.Id -and $_.MainWindowHandle -ne 0 } | Select-Object -First 1
        if ($p) { return $p }
        Start-Sleep -Milliseconds 200
    }
    throw "No separate Explorer window for $path"
}

# Explorer has no "done" signal: wait until the process stops using CPU for 2 s (max 90 s).
function Wait-Idle($process) {
    $deadline = (Get-Date).AddSeconds(90)
    $quiet = 0
    $last = $process.TotalProcessorTime
    while ((Get-Date) -lt $deadline -and $quiet -lt 4) {
        Start-Sleep -Milliseconds 500
        $process.Refresh()
        $now = $process.TotalProcessorTime
        if (($now - $last).TotalMilliseconds -lt 20) { $quiet++ } else { $quiet = 0 }
        $last = $now
    }
}

function Stop-Started($process) {
    $process.CloseMainWindow() | Out-Null
    if (-not $process.WaitForExit(10000)) { $process.Kill() } # a separate Explorer process only
    Start-Sleep -Milliseconds 800
}

function Median($values) {
    $sorted = @($values | Sort-Object)
    $sorted[[int][math]::Floor($sorted.Count / 2)]
}

$results = foreach ($case in $cases) {
    $samples = for ($i = 1; $i -le $Runs; $i++) {
        $p = Start-SeparateExplorer $case.Path
        Wait-Idle $p
        Start-Sleep -Seconds $SettleSeconds
        $p.Refresh()
        [pscustomobject]@{ PrivateWs = Get-PrivateWs $p.Id; Private = $p.PrivateMemorySize64 / 1MB; Ws = $p.WorkingSet64 / 1MB }
        Stop-Started $p
    }
    [pscustomobject]@{
        Case          = $case.Name
        'Private WS'  = '{0:N0} MB' -f (Median ($samples.PrivateWs))
        'Private'     = '{0:N0} MB' -f (Median ($samples.Private))
        'Working set' = '{0:N0} MB' -f (Median ($samples.Ws))
    }
}
$results | Format-Table -AutoSize
