[CmdletBinding()]
param(
  [ValidateRange(1, 32)][int]$Jobs = [Math]::Min(6, [Environment]::ProcessorCount),
  [switch]$Rebuild,
  [switch]$Tests
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$srcDir = Join-Path $root 'src'
$distDir = Join-Path $root 'dist'
$objDir = Join-Path $root '.build_obj'
$iconPath = Join-Path $root 'assets\CheCore.ico'
$outExe = Join-Path $distDir 'CheCore.exe'
if ($Tests) { $outExe = Join-Path $objDir 'CheCoreTests.exe' }

# Locate MinGW-w64 GCC 14+ (prefers local D:\R\rtools45 static posix toolchain, falls back to PATH)
$toolchainBin = $null
$candidates = @(
  'D:\R\rtools45\x86_64-w64-mingw32.static.posix\bin',
  'C:\rtools45\x86_64-w64-mingw32.static.posix\bin',
  'D:\msys64\ucrt64\bin',
  'D:\msys64\mingw64\bin'
)
foreach ($c in $candidates) {
  if ((Test-Path (Join-Path $c 'g++.exe')) -and (Test-Path (Join-Path $c 'windres.exe'))) {
    $toolchainBin = $c
    break
  }
}
if ($toolchainBin) {
  $compiler = Join-Path $toolchainBin 'g++.exe'
  $resourceCompiler = Join-Path $toolchainBin 'windres.exe'
} else {
  $gppCmd = Get-Command 'g++.exe' -ErrorAction SilentlyContinue
  $wrCmd = Get-Command 'windres.exe' -ErrorAction SilentlyContinue
  if (-not $gppCmd -or -not $wrCmd) {
    throw 'MinGW-w64 g++.exe / windres.exe not found. Expected D:\R\rtools45\x86_64-w64-mingw32.static.posix\bin or PATH.'
  }
  $compiler = $gppCmd.Source
  $resourceCompiler = $wrCmd.Source
  $toolchainBin = Split-Path -Parent $compiler
}

if (-not (Test-Path $iconPath)) {
  Write-Host 'Generating application icon...' -ForegroundColor Cyan
  & (Join-Path $root 'scripts\generate-icon.ps1')
}

New-Item -ItemType Directory -Path $distDir -Force | Out-Null
New-Item -ItemType Directory -Path $objDir -Force | Out-Null

$sources = @(Get-ChildItem -LiteralPath $srcDir -Filter '*.cpp' -File -Recurse | Sort-Object FullName | ForEach-Object { $_.FullName })
if ($Tests) {
  $sources = @($sources | Where-Object { [IO.Path]::GetFileName($_) -ne 'main.cpp' })
  $sources += Join-Path $root 'tests\native_tests.cpp'
}
if ($sources.Count -eq 0) { throw "No C++ source files found in $srcDir" }

# Parallel GCC LTO writes unquoted temp paths into a generated Makefile.
# A serial LTO link keeps the same optimization level in paths with spaces.
$tcRoot = Split-Path (Split-Path $toolchainBin -Parent) -Parent
$makeExe = @(
  (Join-Path $toolchainBin 'make.exe'),
  (Join-Path $tcRoot 'usr\bin\make.exe')
) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (!$makeExe) {
  $makeCmd = Get-Command make.exe -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($makeCmd) { $makeExe = $makeCmd.Source }
}
$useMingwMake = $false
if (!$makeExe) {
  $makeExe = @(
    (Join-Path $toolchainBin 'mingw32-make.exe'),
    (Join-Path $tcRoot 'usr\bin\mingw32-make.exe')
  ) | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
  if (!$makeExe) {
    $mingwCmd = Get-Command mingw32-make.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($mingwCmd) { $makeExe = $mingwCmd.Source }
  }
  if ($makeExe) { $useMingwMake = $true }
}
$lto = if ($objDir -match '\s' -or !$makeExe) { '-flto=1' } else { '-flto=auto' }
$cxxFlags = @(
  '-std=c++20',
  '-O2',
  $lto,
  '-fno-rtti',
  '-Wall',
  '-Wextra',
  '-Wno-unused-parameter',
  '-Wno-stringop-overread',
  '-DUNICODE',
  '-D_UNICODE',
  '-DNOMINMAX',
  '-DWIN32_LEAN_AND_MEAN',
  '-ffunction-sections',
  '-fdata-sections'
)

$ldFlags = @(
  $lto,
  '-municode',
  '-mwindows',
  '-static',
  '-Wl,--gc-sections,--no-insert-timestamp,--nxcompat,--dynamicbase,--high-entropy-va',
  '-s'
)

$sysLibs = @(
  '-lkernel32',
  '-luser32',
  '-lgdi32',
  '-lshell32',
  '-ladvapi32',
  '-lhid',
  '-lsetupapi',
  '-lpsapi'
)

# Avoid changing the caller's PATH and TEMP after a build. The lock also
# prevents two builds from reusing a half-written object or resource.
$oldPath, $oldTemp, $oldTmp, $oldMake = $env:PATH, $env:TEMP, $env:TMP, $env:MAKE
$lock = [IO.File]::Open((Join-Path $objDir 'build.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
try {
  $makeDir = if ($makeExe) { Split-Path -Parent $makeExe } else { $null }
  $env:PATH = if ($makeDir -and ($makeDir -ine $toolchainBin)) { "$toolchainBin;$makeDir;$oldPath" } else { "$toolchainBin;$oldPath" }
  if ($useMingwMake -and !$oldMake) { $env:MAKE = 'mingw32-make' }
  $env:TEMP = $env:TMP = $objDir
  $resObj = Join-Path $objDir 'resource.o'
  $resStamp = "$resObj.key"
  $resKey = @(
    $resourceCompiler,
    (Get-FileHash -LiteralPath (Join-Path $srcDir 'resource.rc')).Hash,
    (Get-FileHash -LiteralPath (Join-Path $srcDir 'CheCore.manifest')).Hash,
    (Get-FileHash -LiteralPath $iconPath).Hash
  ) -join '|'
  if ($Rebuild -or !(Test-Path -LiteralPath $resObj) -or !(Test-Path -LiteralPath $resStamp) -or
      [IO.File]::ReadAllText($resStamp) -ne $resKey) {
    # windres passes -I through a second preprocessor command which drops
    # quotes around directories containing spaces. Keep that invocation relative.
    Push-Location -LiteralPath $srcDir
    try {
      & $resourceCompiler -I . 'resource.rc' -O coff -o '..\.build_obj\resource.o.tmp'
      if ($LASTEXITCODE -ne 0) {
        Remove-Item -LiteralPath '..\.build_obj\resource.o.tmp' -Force -ErrorAction SilentlyContinue
        throw "windres.exe failed ($LASTEXITCODE)"
      }
      Move-Item -LiteralPath '..\.build_obj\resource.o.tmp' -Destination '..\.build_obj\resource.o' -Force
      [IO.File]::WriteAllText($resStamp, $resKey)
    } finally {
      Pop-Location
    }
  }

  # Hash the small set of project headers and each translation unit independently.
  # Missing objects, changed flags, toolchain or headers invalidate the cache.
  $headers = Get-ChildItem -LiteralPath $srcDir -Filter '*.hpp' -File -Recurse | Sort-Object FullName
  $key = @($compiler, (Get-Item -LiteralPath $compiler).LastWriteTimeUtc.Ticks,
           ($cxxFlags -join ' '), (Get-FileHash -LiteralPath $PSCommandPath).Hash,
           (($headers | ForEach-Object { $_.FullName.Substring($root.Length) + (Get-FileHash -LiteralPath $_.FullName).Hash }) -join ',')) -join '|'
  $objects = @()
  $pending = foreach ($file in $sources) {
    # Mirror source folders so identically named files cannot collide.
    $relative = $file.Substring($root.Length + 1)
    $obj = Join-Path $objDir ([IO.Path]::ChangeExtension($relative, 'o'))
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($obj)) | Out-Null
    $objects += $obj
    $stamp = "$obj.key"
    $hash = "$key|$((Get-FileHash -LiteralPath $file).Hash)"
    if ($Rebuild -or !(Test-Path -LiteralPath $obj) -or !(Test-Path -LiteralPath $stamp) -or
        [IO.File]::ReadAllText($stamp) -ne $hash) {
      [PSCustomObject]@{ Source=$file; Object=$obj; Key=$hash; Stamp=$stamp }
    }
  }
  $queue = @($pending | Where-Object { $_ })
  Write-Host "Compiling $($queue.Count)/$($sources.Count) files with up to $Jobs jobs..." -ForegroundColor Cyan
  for ($i=0; $i -lt $queue.Count; $i+=$Jobs) {
    $running = @()
    try {
      foreach ($unit in $queue[$i..([Math]::Min($queue.Count, $i+$Jobs)-1)]) {
        $opt = [Diagnostics.ProcessStartInfo]::new()
        $opt.FileName = $compiler
        $opt.WorkingDirectory = $root
        $opt.UseShellExecute = $false
        $opt.CreateNoWindow = $true
        $opt.RedirectStandardError = $true
        $opt.Arguments = ($cxxFlags -join ' ') + ' -Isrc -c "' + $unit.Source + '" -o "' + $unit.Object + '.tmp"'
        $process = [Diagnostics.Process]::Start($opt)
        $running += [PSCustomObject]@{ P=$process; Unit=$unit; Errors=$process.StandardError.ReadToEndAsync() }
      }
    } finally {
      $failed = $false
      foreach ($job in $running) {
        $job.P.WaitForExit()
        $diagnostics = $job.Errors.GetAwaiter().GetResult()
        if ($diagnostics) { Write-Host $diagnostics }
        if ($job.P.ExitCode -eq 0) {
          Move-Item -LiteralPath "$($job.Unit.Object).tmp" -Destination $job.Unit.Object -Force
          [IO.File]::WriteAllText($job.Unit.Stamp, $job.Unit.Key)
        } else {
          Remove-Item -LiteralPath "$($job.Unit.Object).tmp" -Force -ErrorAction SilentlyContinue
          $failed = $true
        }
        $job.P.Dispose()
      }
    }
    if ($failed) { throw 'C++ compilation failed. See the diagnostics above.' }
  }
  # Keep dist for the finished program. Link and back up within the
  # project-local build cache, on the same volume as the destination.
  $leaf = [IO.Path]::GetFileName($outExe)
  $tmpExe = Join-Path $objDir "$leaf.new"
  $allArgs = $cxxFlags + $objects + @($resObj) + $ldFlags + @('-o', $tmpExe) + $sysLibs
  & $compiler @allArgs
  if ($LASTEXITCODE -ne 0) { throw "Link failed ($LASTEXITCODE)" }
  # Never delete the last good executable if a build or file replacement fails.
  if (Test-Path -LiteralPath $outExe) {
    [IO.File]::Replace($tmpExe, $outExe, (Join-Path $objDir "$leaf.prev"))
  } else {
    [IO.File]::Move($tmpExe, $outExe)
  }
  $fi = Get-Item -LiteralPath $outExe
  Write-Host ("Build succeeded: {0} ({1:N1} KiB)" -f $fi.FullName, ($fi.Length / 1KB)) -ForegroundColor Green
} finally {
  $env:PATH, $env:TEMP, $env:TMP, $env:MAKE = $oldPath, $oldTemp, $oldTmp, $oldMake
  $lock.Dispose()
}
