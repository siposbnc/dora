<#
.SYNOPSIS
  Creates test folders for performance work (see docs/benchmarks.md, section 3).
.EXAMPLE
  ./tools/make-corpus.ps1 -Root D:\Dev\dora-corpus              # flat-1k, flat-10k, flat-100k
  ./tools/make-corpus.ps1 -Root D:\Dev\dora-corpus -Sets flat-100k
#>
param(
    [Parameter(Mandatory)] [string] $Root,
    [string[]] $Sets = @('flat-1k', 'flat-10k', 'flat-100k')
)
$ErrorActionPreference = 'Stop'

$counts = @{ 'flat-1k' = 1000; 'flat-10k' = 10000; 'flat-100k' = 100000 }
$extensions = '.txt', '.png', '.jpg', '.pdf', '.docx', '.cpp', '.h', '.json', '.mp4', '.zip', '.log', '.md'
$words = 'report', 'IMG', 'screenshot', 'notes', 'build', 'invoice', 'draft', 'photo', 'backup', 'data'

foreach ($set in $Sets) {
    if (-not $counts.ContainsKey($set)) { throw "Unknown set '$set'. Known: $($counts.Keys -join ', ')" }
    $dir = Join-Path $Root $set
    $n = $counts[$set]
    if ((Test-Path $dir) -and ([IO.Directory]::EnumerateFileSystemEntries($dir) | Measure-Object).Count -ge $n) {
        Write-Host "$set already exists ($dir)"
        continue
    }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $rng = [Random]::new(42)   # deterministic: same corpus on every machine
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $folders = [Math]::Max(5, [int]($n / 50))
    for ($i = 0; $i -lt $folders; $i++) {
        [IO.Directory]::CreateDirectory((Join-Path $dir ("folder-{0}" -f $i))) | Out-Null
    }
    for ($i = 0; $i -lt $n - $folders; $i++) {
        $name = '{0}-{1}{2}' -f $words[$rng.Next($words.Length)], $i, $extensions[$rng.Next($extensions.Length)]
        $fs = [IO.File]::Create((Join-Path $dir $name))
        # Small sizes only: NTFS really allocates what SetLength asks for (100k x 2 KB ~ 0.4 GB on disk).
        $fs.SetLength($rng.Next(0, 2048))
        $fs.Dispose()
    }
    Write-Host ("{0}: {1:N0} items in {2:N1} s -> {3}" -f $set, $n, $sw.Elapsed.TotalSeconds, $dir)
}
