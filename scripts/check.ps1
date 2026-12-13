# Offline regression suite. Does not start the resident daemon or talk to hardware.
[CmdletBinding()]
param([switch]$SkipBuild, [switch]$UpdatePreviews)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'dist\CheCore.exe'
$tests = Join-Path $root '.build_obj\CheCoreTests.exe'
$work = Join-Path $root '.build_obj\checks'
New-Item -ItemType Directory -Path $work -Force | Out-Null

if (!$SkipBuild) {
    & (Join-Path $root 'build.ps1')
    & (Join-Path $root 'build.ps1') -Tests
}

function Invoke-Checked([string]$program, [string[]]$arguments, [int]$expected = 0) {
    $output = & $program @arguments | Out-String
    if ($LASTEXITCODE -ne $expected) { throw "Unexpected exit code $LASTEXITCODE, $program $arguments. $output" }
    return $output.Trim()
}

$summary = Invoke-Checked $tests @()
if ($summary -notmatch '^PASS ') { throw "Native suite failed. $summary" }
Write-Host $summary -ForegroundColor Green

# Inspect the import table rather than checking for DLL name strings. Dynamic
# LoadLibrary calls in the panel are expected to contain these strings.
$bins = @('D:\R\rtools45\x86_64-w64-mingw32.static.posix\bin',
          'C:\rtools45\x86_64-w64-mingw32.static.posix\bin','D:\msys64\ucrt64\bin','D:\msys64\mingw64\bin')
$objdump = $bins | ForEach-Object { Join-Path $_ 'objdump.exe' } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (!$objdump) { $objdump = (Get-Command objdump.exe).Source }
$imports = Invoke-Checked $objdump @('-p',$exe)
if ($imports -notmatch 'DLL Name:\s+KERNEL32\.dll' -or
    $imports -match 'DLL Name:\s+(d2d1|dwrite|d3d\w*|dxgi|dwmapi|windowscodecs|ole32|oleaut32|wbem\w*|libgcc\S*|libstdc\S*|libwinpthread\S*)\.dll') {
    throw 'Unexpected static GUI, COM, WMI or non-system runtime import'
}
Write-Host "PASS resident import table"

# Check every ICO frame, including the small 125% and 150% shell sizes.
$icons = [IO.File]::ReadAllBytes((Join-Path $root 'assets\CheCore.ico'))
$sizes = @(16,20,24,32,40,48,64,128,256)
if ([BitConverter]::ToUInt16($icons,2) -ne 1 -or [BitConverter]::ToUInt16($icons,4) -ne $sizes.Count) {
    throw 'Invalid ICO header'
}
foreach ($i in 0..($sizes.Count-1)) {
    $entry = 6+$i*16
    $len = [BitConverter]::ToUInt32($icons,$entry+8)
    $offset = [BitConverter]::ToUInt32($icons,$entry+12)
    if ($icons[$entry] -ne ($sizes[$i]%256) -or $len+$offset -gt $icons.Length -or
        [BitConverter]::ToString($icons,$offset,8) -ne '89-50-4E-47-0D-0A-1A-0A') { throw "Bad ICO frame $i" }
}
Write-Host "PASS $($sizes.Count) shell icon sizes"

$previewExe = Join-Path $work 'CheCore.exe'
Copy-Item -LiteralPath $exe -Destination $previewExe -Force
$cases = @(
    @('mouse',    'dark',  'preview-dark.png'),
    @('mouse',    'light', 'preview-light.png'),
    @('mouse',    'dark',  'preview-dark-expanded.png','--expanded'),
    @('cooling',  'dark',  'preview-cooling.png'),
    @('cooling',  'light', 'preview-cooling-light.png'),
    @('cooling',  'dark',  'preview-curve.png','--expanded'),
    @('lighting', 'dark',  'preview-lighting.png'),
    @('lighting', 'light', 'preview-lighting-light.png'),
    @('lighting', 'dark',  'preview-memory.png','--expanded')
)
foreach ($case in $cases) {
    $path = Join-Path $work $case[2]
    $options = @('--render-preview',$path,$case[1],'--page',$case[0])
    if ($case.Count -gt 3) { $options += $case[3] }
    $result = Invoke-Checked $previewExe $options
    if ($result -notmatch '^RENDERED_OK' -or (Get-Item -LiteralPath $path).Length -lt 1024) { throw "Render failed $path" }
    if ($UpdatePreviews) { Copy-Item -LiteralPath $path -Destination (Join-Path $root 'assets') -Force }
}
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'offline.png'),'dark','--offline','--dpi','120')
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'invalid.png'),'dark','--page','invalid') 2
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'invalid.png'),'dark','--dpi','0') 2
foreach ($name in 'config.json','bios_baseline.json') {
    if (Test-Path -LiteralPath (Join-Path $work $name)) { throw "Offline checks created unexpected file $name" }
}
Write-Host "PASS theme, page, DPI, offline and expanded previews"
$bench = Invoke-Checked $previewExe @('--bench-ui')
if ($bench -notmatch 'OK_LIVE' -or $bench -notmatch 'wakeOk=YES' -or $bench -notmatch 'GfxDlls_Hibernated:\s+NONE') {
    throw "Wake or render failure. $bench"
}
Write-Host $bench
