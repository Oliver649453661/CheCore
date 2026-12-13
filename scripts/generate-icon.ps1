# Source artwork for the application icon. No font, browser or external asset required.
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSEdition -ne 'Desktop' -or [Threading.Thread]::CurrentThread.ApartmentState -ne 'STA') {
    & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" -STA -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath
    if ($LASTEXITCODE -ne 0) { throw "Icon generation failed ($LASTEXITCODE)" }
    return
}
Add-Type -AssemblyName PresentationCore, WindowsBase
$assets = Join-Path (Split-Path -Parent $PSScriptRoot) 'assets'
New-Item -ItemType Directory -Path $assets -Force | Out-Null

function New-IconGradient([string]$from, [string]$to, [double]$angle = 90) {
    [Windows.Media.LinearGradientBrush]::new(
        [Windows.Media.ColorConverter]::ConvertFromString($from),
        [Windows.Media.ColorConverter]::ConvertFromString($to), $angle)
}

function New-IconFrame([int]$size) {
    $art = [Windows.Media.DrawingVisual]::new()
    $dc = $art.RenderOpen()
    $compact = $size -le 24
    $frame = [Windows.Rect]::new(16, 16, 480, 480)
    $edge = [Windows.Media.Pen]::new((New-IconGradient '#5F607F' '#13131F'), 5)
    $dc.DrawRoundedRectangle((New-IconGradient '#302A48' '#0C0C17' 62), $edge, $frame, 117, 117)

    # An open hexagonal C wrapped around an isolated core. Keep the gap wide at 16 px.
    if ($compact) {
        $dc.PushTransform([Windows.Media.ScaleTransform]::new(1.13, 1.13, 256, 256))
    }
    $shell = [Windows.Media.Geometry]::Parse(
        'M 397,143 Q 413,152 413,170 L 413,215 L 338,215 L 338,193 L 256,146 L 161,201 L 161,311 L 256,366 L 338,319 L 338,297 L 413,297 L 413,342 Q 413,360 397,369 L 273,441 Q 256,451 239,441 L 103,362 Q 86,352 86,334 L 86,178 Q 86,160 103,150 L 239,71 Q 256,61 273,71 Z')
    $dc.DrawGeometry((New-IconGradient '#E4D7FF' '#B082FF' 65), $null, $shell)
    $dc.DrawGeometry((New-IconGradient '#7547D8' '#B47CFF' 15), $null,
        [Windows.Media.Geometry]::Parse('M 86,178 L 161,201 L 161,311 L 86,334 Z'))
    $dc.DrawGeometry((New-IconGradient '#8155F4' '#ADC8FF' 0), $null,
        [Windows.Media.Geometry]::Parse('M 86,334 L 161,311 L 256,366 L 338,319 L 338,297 L 413,297 L 413,342 Q 413,360 397,369 L 273,441 Q 256,451 239,441 L 103,362 Q 86,352 86,334 Z'))
    $dc.DrawGeometry((New-IconGradient '#FFFFFF' '#D2D6FF' 80), $null,
        [Windows.Media.Geometry]::Parse('M 256,205 L 300,230 L 300,282 L 256,307 L 212,282 L 212,230 Z'))
    if ($compact) { $dc.Pop() }
    $dc.Close()
    $dpi = 96.0 * $size / 512
    $bitmap = [Windows.Media.Imaging.RenderTargetBitmap]::new($size, $size, $dpi, $dpi, [Windows.Media.PixelFormats]::Pbgra32)
    $bitmap.Render($art)
    $encoder = [Windows.Media.Imaging.PngBitmapEncoder]::new()
    $encoder.Frames.Add([Windows.Media.Imaging.BitmapFrame]::Create($bitmap))
    $stream = [IO.MemoryStream]::new()
    try { $encoder.Save($stream); return ,$stream.ToArray() }
    finally { $stream.Dispose() }
}

[IO.File]::WriteAllBytes((Join-Path $assets 'CheCore.png'), (New-IconFrame 512))
$sizes = @(16, 20, 24, 32, 40, 48, 64, 128, 256)
$frames = [Collections.Generic.List[byte[]]]::new()
foreach ($size in $sizes) { $frames.Add((New-IconFrame $size)) }
$writer = [IO.BinaryWriter]::new([IO.File]::Create((Join-Path $assets 'CheCore.ico')))
try {
    $writer.Write([uint16]0)
    $writer.Write([uint16]1)
    $writer.Write([uint16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $dim = [byte]($sizes[$i] % 256)
        $writer.Write($dim)
        $writer.Write($dim)
        $writer.Write([uint16]0)
        $writer.Write([uint16]1)
        $writer.Write([uint16]32)
        $writer.Write([uint32]$frames[$i].Length)
        $writer.Write([uint32]$offset)
        $offset += $frames[$i].Length
    }
    foreach ($frame in $frames) { $writer.Write($frame) }
} finally { $writer.Dispose() }
Write-Host "Generated CheCore.png and $($sizes.Count) ICO frames."
