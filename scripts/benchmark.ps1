# Compare two local builds. UI runs are isolated from the user's config and the
# live daemon. -Backend additionally requests read-only probes of real devices.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Baseline,
    [string]$Candidate = (Join-Path (Split-Path -Parent $PSScriptRoot) 'dist\CheCore.exe'),
    [ValidateRange(1,31)][int]$Rounds = 7,
    [switch]$Backend
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$work = Join-Path $root ("dist\bench\" + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$inv = [Globalization.CultureInfo]::InvariantCulture
$cases = @{ base = $Baseline; next = $Candidate }
$rows = [Collections.Generic.List[object]]::new()
$notComparable = [Collections.Generic.HashSet[string]]::new()
foreach ($key in @('base','next')) {
    $dir = New-Item -ItemType Directory -Path (Join-Path $work $key) -Force
    $exe = Join-Path $dir.FullName 'CheCore.exe'
    Copy-Item -LiteralPath $cases[$key] -Destination $exe
    $cases[$key] = $exe
    Write-Host "$key $((Get-FileHash -LiteralPath $exe).Hash)"
}

function Add-Metric([string]$Name,[double]$Value) {
    $rows.Add([PSCustomObject]@{ Round=$round; Build=$key; Metric=$Name; Value=$Value })
}

function Get-Median([double[]]$values) {
    $sorted = @($values | Sort-Object)
    $half = [int][Math]::Floor($sorted.Count / 2)
    if ($sorted.Count % 2) { return $sorted[$half] }
    return ($sorted[$half-1] + $sorted[$half]) / 2
}

function Invoke-Benchmark([string]$mode) {
    $exe = $cases[$key]
    $out = & $exe "--bench-$mode" | Out-String
    if ($LASTEXITCODE -ne 0 -or !$out -or $out -match 'FAILED|STALE!|wakeOk=NO') {
        throw "$key failed $mode in round $round. $out"
    }
    if ($mode -eq 'ui' -and ($out -notmatch 'OK_LIVE' -or $out -notmatch 'wakeOk=YES' -or
            $out -notmatch 'GfxDlls_Hibernated:\s+NONE' -or $out -match 'ScrollFastBlit\(200\):\s+0\.0 ')) {
        throw "Unexpected benchmark state. $out"
    }
    if ($mode -eq 'backend') {
        if ($out -notmatch 'MouseColdProbe:[^\r\n]*conn=1') {
            [void]$notComparable.Add('MouseColdProbe_ms')
            [void]$notComparable.Add('MouseWarmPoll_ms')
            Write-Warning "Cold mouse probe incomplete ($key, round $round). Keeping raw times only."
        }
        if ($out -notmatch 'MbColdProbe:[^\r\n]*fans=1') { [void]$notComparable.Add('MbWarmPoll_ms') }
        if ($out -notmatch 'KeyboardColdProbe:[^\r\n]*conn=1') { [void]$notComparable.Add('KeyboardColdProbe_ms') }
        if ($out -notmatch 'FullWarmParallel:[^\r\n]*mouse=1, rgb=1') {
            [void]$notComparable.Add('FullWarmParallel_ms')
        }
    }
    $log = Join-Path (Split-Path -Parent $exe) "$round-$mode.txt"
    [IO.File]::WriteAllText($log,$out)
    foreach ($line in ($out -split '\r?\n')) {
        if ($line -match '^([\w+]+)(?:\(.+?\))?:\s+([\d.]+)\s+(us|ms)') {
            Add-Metric "$($Matches[1])_$($Matches[3])" ([double]::Parse($Matches[2],$inv))
        }
        if ($line -match '^(Mem_\w+):\s+WS=([\d.]+) KB, Private=([\d.]+) KB') {
            Add-Metric "$($Matches[1])_WS_KiB" ([double]::Parse($Matches[2],$inv))
            Add-Metric "$($Matches[1])_Private_KiB" ([double]::Parse($Matches[3],$inv))
        }
        if ($line -match '(deepWake|softWake)=([\d.]+) ms') {
            Add-Metric "$($Matches[1])_ms" ([double]::Parse($Matches[2],$inv))
        }
    }
}

for ($round=1; $round -le $Rounds; $round++) {
    $order = if ($round % 2) { 'base','next' } else { 'next','base' }
    foreach ($key in $order) {
        Invoke-Benchmark 'ui'
        if ($Backend) { Invoke-Benchmark 'backend' }
    }
    Write-Host "Round $round/$Rounds"
}
$results = foreach ($group in ($rows | Group-Object Metric)) {
    if ($notComparable.Contains($group.Name)) { continue }
    $b = @($group.Group | Where-Object Build -eq 'base' | Select-Object -ExpandProperty Value)
    $n = @($group.Group | Where-Object Build -eq 'next' | Select-Object -ExpandProperty Value)
    if ($b.Count -ne $Rounds -or $n.Count -ne $Rounds) { continue }
    $old = Get-Median $b
    $new = Get-Median $n
    # Older LTO builds hoisted the entire unchanged-snapshot loop. Such
    # sub-nanosecond values are not measurements of the comparison routine.
    if ($group.Name -eq 'TelemetryNoop_us' -and $old -lt 0.001) { continue }
    $delta = if ($old -gt 0) { [Math]::Round(($new/$old-1)*100,1) } else { $null }
    [PSCustomObject]@{ Metric=$group.Name; Baseline=$old; Candidate=$new; ChangePct=$delta }
}
$csvOptions = @{}
if ($PSVersionTable.PSVersion.Major -lt 6) { $csvOptions.NoTypeInformation = $true }
$rows | Export-Csv -LiteralPath (Join-Path $work 'samples.csv') -Encoding utf8 @csvOptions
$results | Export-Csv -LiteralPath (Join-Path $work 'median.csv') -Encoding utf8 @csvOptions
Write-Host "Logs and CSV files in $work"
$results | Format-Table -AutoSize
