<#
.SYNOPSIS
  Measures Dora's memory (benchmarks.md, M8): starts Dora on each test folder, waits until the
  folder is listed, lets it settle, and reads its memory from Windows. Dora is closed between runs.

  Private WS  = private working set (RAM used only by Dora; what Task Manager shows as "Memory").
  Private     = private bytes (all committed private memory, including paged out).
  ShellHost   = Dora.ShellHost.exe (thumbnails, separate process), private working set.

.EXAMPLE
  ./tools/bench-memory.ps1                      # default corpus D:\Dev\dora-corpus, 3 runs each
  ./tools/bench-memory.ps1 -Runs 5 -Corpus E:\corpus
#>
param(
    [string] $Corpus = 'D:\Dev\dora-corpus',
    [int] $Runs = 3,
    [int] $SettleSeconds = 4
)
$ErrorActionPreference = 'Stop'

$pkg = Get-AppxPackage Dora.FileManager | Sort-Object Version -Descending | Select-Object -First 1
if (-not $pkg) { throw 'Dora is not installed (run ./build.ps1 -Deploy or install the package).' }
$app = "shell:AppsFolder\$($pkg.PackageFamilyName)!App"
$log = Join-Path $env:LOCALAPPDATA "Packages\$($pkg.PackageFamilyName)\LocalState\perf.log"

$empty = Join-Path $Corpus 'empty'
New-Item -ItemType Directory -Force $empty | Out-Null
$cases = @(
    @{ Name = 'Empty folder'; Path = $empty },
    @{ Name = '1,000 files'; Path = Join-Path $Corpus 'flat-1k' },
    @{ Name = '10,000 files'; Path = Join-Path $Corpus 'flat-10k' },
    @{ Name = '100,000 files'; Path = Join-Path $Corpus 'flat-100k' }
) | Where-Object { Test-Path $_.Path }

function Stop-Dora {
    Get-Process Dora.App -ErrorAction SilentlyContinue | ForEach-Object {
        $_.CloseMainWindow() | Out-Null
        if (-not $_.WaitForExit(8000)) { $_.Kill() }
    }
    Start-Sleep -Milliseconds 800
}

function Get-PrivateWs([int] $processId) {
    $c = Get-CimInstance Win32_PerfFormattedData_PerfProc_Process -Filter "IDProcess = $processId" -ErrorAction SilentlyContinue
    if ($c) { [double]$c.WorkingSetPrivate / 1MB } else { [double]::NaN }
}

function Measure-Dora {
    $p = Get-Process Dora.App | Select-Object -First 1
    $p.Refresh()
    $host_ = Get-Process Dora.ShellHost -ErrorAction SilentlyContinue | Select-Object -First 1
    [pscustomobject]@{
        PrivateWs = Get-PrivateWs $p.Id
        Private   = $p.PrivateMemorySize64 / 1MB
        Ws        = $p.WorkingSet64 / 1MB
        ShellHost = if ($host_) { Get-PrivateWs $host_.Id } else { 0 }
    }
}

function Wait-Listed([string] $path, [int] $lines) {
    $deadline = (Get-Date).AddSeconds(60)
    while ((Get-Date) -lt $deadline) {
        $new = Get-Content $log -ErrorAction SilentlyContinue | Select-Object -Skip $lines
        if ($new | Where-Object { $_ -like "load`t$path`t*" }) { return $true }
        Start-Sleep -Milliseconds 200
    }
    return $false
}

function Median($values) {
    $sorted = @($values | Sort-Object)
    $sorted[[int][math]::Floor($sorted.Count / 2)]
}

Stop-Dora
$results = foreach ($case in $cases) {
    $samples = for ($i = 1; $i -le $Runs; $i++) {
        $before = @(Get-Content $log -ErrorAction SilentlyContinue).Count
        Start-Process $app -ArgumentList "`"$($case.Path)`""
        if (-not (Wait-Listed $case.Path $before)) { Write-Warning "$($case.Name): not listed within 60 s"; Stop-Dora; continue }
        Start-Sleep -Seconds $SettleSeconds
        Measure-Dora
        Stop-Dora
    }
    [pscustomobject]@{
        Case          = $case.Name
        'Private WS'  = '{0:N0} MB' -f (Median ($samples.PrivateWs))
        'Private'     = '{0:N0} MB' -f (Median ($samples.Private))
        'Working set' = '{0:N0} MB' -f (Median ($samples.Ws))
        'ShellHost'   = '{0:N0} MB' -f (Median ($samples.ShellHost))
    }
}
$results | Format-Table -AutoSize
