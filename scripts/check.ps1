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
    @('mouse',    'dark',  'preview-dark-expanded.png','--expanded','--color','#2563EB'),
    @('keyboard', 'dark',  'preview-keyboard.png','--color','#22C55E'),
    @('keyboard', 'light', 'preview-keyboard-light.png','--color','#22C55E'),
    @('cooling',  'dark',  'preview-cooling.png','--color','#38BDF8'),
    @('cooling',  'light', 'preview-cooling-light.png','--color','#38BDF8'),
    @('cooling',  'dark',  'preview-curve.png','--expanded','--color','#EF4444'),
    @('lighting', 'dark',  'preview-lighting.png','--color','#22C55E'),
    @('lighting', 'light', 'preview-lighting-light.png','--color','#22C55E'),
    @('lighting', 'dark',  'preview-memory.png','--expanded','--color','#F59E0B')
)
foreach ($case in $cases) {
    $path = Join-Path $work $case[2]
    $options = @('--render-preview',$path,$case[1],'--page',$case[0])
    if ($case.Count -gt 3) { $options += $case[3..($case.Count-1)] }
    $result = Invoke-Checked $previewExe $options
    if ($result -notmatch '^RENDERED_OK' -or (Get-Item -LiteralPath $path).Length -lt 1024) { throw "Render failed $path" }
    if ($UpdatePreviews) { Copy-Item -LiteralPath $path -Destination (Join-Path $root 'assets') -Force }
}
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'offline.png'),'dark','--offline','--dpi','120')
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'invalid.png'),'dark','--page','invalid') 2
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'invalid.png'),'dark','--dpi','0') 2
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'invalid.png'),'dark','--color','red') 2
$null = Invoke-Checked $previewExe @('--render-preview',(Join-Path $work 'invalid.png'),'dark','--color') 2
$colors = foreach ($color in 'ffffff','#000000','#22c55e','off') {
    $png = Join-Path $work ("theme-" + $color.TrimStart('#') + ".png")
    $null = Invoke-Checked $previewExe @('--render-preview',$png,'light','--page','mouse','--color',$color)
    (Get-FileHash -LiteralPath $png).Hash
}
if (@($colors | Sort-Object -Unique).Count -ne 4) { throw 'Changing the light did not change the mouse page' }
foreach ($name in 'config.json','bios_baseline.json') {
    if (Test-Path -LiteralPath (Join-Path $work $name)) { throw "Offline checks created unexpected file $name" }
}
Write-Host "PASS light colors, themes, pages, DPI, offline and expanded previews"
$bench = Invoke-Checked $previewExe @('--bench-ui')
if ($bench -notmatch 'OK_LIVE' -or $bench -notmatch 'wakeOk=YES' -or $bench -notmatch 'GfxDlls_Hibernated:\s+NONE') {
    throw "Wake or render failure. $bench"
}
Write-Host $bench
