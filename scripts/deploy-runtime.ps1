# Upgrade an already protected runtime. The GUI creates its ACL and task on first
# use. A normal build never touches the elevated executable, config or baseline.
[CmdletBinding()]
param(
    [string]$LogPath = '',
    [switch]$VerifyHardware,
    [switch]$CheckOnly,
    [ValidatePattern('^[0-9A-Fa-f]{64}$')][string]$ExpectedHash,
    [ValidatePattern('^\d{8}-\d{6}-\d{3}$')][string]$RunId = (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'dist\CheCore.exe'
$runtime = Join-Path $root 'runtime'
$target = Join-Path $runtime 'CheCore.exe'
$backup = Join-Path $runtime "backups\$RunId"
$journal = Join-Path $backup 'deploy.log'
$taskName = 'CheCore_AutoStart'
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
$sourceHash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash
if ($ExpectedHash -and $sourceHash -ne $ExpectedHash) { throw 'Build changed since validation.' }

function Assert-Protected([string]$Path) {
    $item = Get-Item -LiteralPath $Path -Force
    if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Unexpected link at $Path" }
    $acl = Get-Acl -LiteralPath $Path
    $allowed = @('S-1-5-18','S-1-5-32-544')
    $owner = $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value
    if ($owner -notin $allowed) { throw "Unexpected runtime owner at $Path" }
    $writes = [Security.AccessControl.FileSystemRights]'Write,Delete,DeleteSubdirectoriesAndFiles,ChangePermissions,TakeOwnership'
    $genericWriteMask = 0x50000000 # GENERIC_WRITE (0x40000000) | GENERIC_ALL (0x10000000)
    $rules = $acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])
    foreach ($rule in $rules) {
        $rawRights = [int]$rule.FileSystemRights
        if ($rule.AccessControlType -eq 'Allow' -and
            (($rule.FileSystemRights -band $writes) -or ($rawRights -band $genericWriteMask)) -and
            $rule.IdentityReference.Value -notin $allowed) { throw "Runtime is writable outside Administrators/SYSTEM: $Path" }
    }
}

function Get-LaunchTask {
    $task = Get-ScheduledTask -TaskPath '\' -TaskName $taskName -ErrorAction SilentlyContinue
    if ($task) {
        if ($task.Actions.Count -ne 1) {
            throw 'The scheduled task does not target this protected CheCore installation.'
        }
        $execPath = [string]$task.Actions[0].Execute
        $execArgs = [string]$task.Actions[0].Arguments
        if (!$execPath -or $execPath.Trim('"') -ine $target -or
            $execArgs.Trim() -ne '--startup' -or $task.Principal.RunLevel -ne 'Highest') {
            throw 'The scheduled task does not target this protected CheCore installation.'
        }
    }
    return $task
}

Assert-Protected $runtime
Assert-Protected $target
$task = Get-LaunchTask
if ($CheckOnly) {
    Write-Host "Preflight OK. Source $sourceHash, current $((Get-FileHash -LiteralPath $target).Hash)"
    Write-Host "Runtime $runtime, scheduled task $($task.State), backup destination $backup"
    return
}

if (!$admin) {
    # Only the unelevated caller writes an optional user-chosen log path.
    $params = @('-NoProfile','-NonInteractive','-ExecutionPolicy','Bypass','-File',"""$PSCommandPath""",
                '-ExpectedHash',$sourceHash,'-RunId',$RunId)
    if ($VerifyHardware) { $params += '-VerifyHardware' }
    $ps = Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe'
    $process = Start-Process -FilePath $ps -Verb RunAs -ArgumentList $params -WindowStyle Hidden -PassThru
    $process.WaitForExit()
    if (Test-Path -LiteralPath $journal) {
        Get-Content -LiteralPath $journal -Encoding UTF8 | ForEach-Object { Write-Host $_ }
        if ($LogPath) { Copy-Item -LiteralPath $journal -Destination $LogPath -ErrorAction Stop }
    }
    if ($process.ExitCode -ne 0) { throw "Runtime upgrade failed ($($process.ExitCode)). Check $journal" }
    if (!(Test-Path -LiteralPath $journal) -or (Get-FileHash -LiteralPath $target).Hash -ne $sourceHash) {
        throw 'The elevated upgrade did not publish the verified executable.'
    }
    return
}

$backups = Split-Path -Parent $backup
if (!(Test-Path -LiteralPath $backups)) { New-Item -ItemType Directory -Path $backups | Out-Null }
Assert-Protected $backups
New-Item -ItemType Directory -Path $backup | Out-Null
Assert-Protected $backup

function Write-DeployLog([string]$Message) {
    $line = "$(Get-Date -Format 'HH:mm:ss.fff') $Message"
    Write-Host $line
    Add-Content -LiteralPath $journal -Value $line -Encoding UTF8
}

function Get-RuntimeProcesses {
    Get-Process -Name CheCore -ErrorAction SilentlyContinue | Where-Object { $_.Path -ieq $target }
}

function Get-DaemonId {
    $hwnd = [CheCore.Deployment]::FindWindowW('CheCore_Daemon_Wnd',[IntPtr]::Zero)
    if ($hwnd -eq [IntPtr]::Zero) { return 0 }
    [uint32]$ownerId = 0
    [void][CheCore.Deployment]::GetWindowThreadProcessId($hwnd,[ref]$ownerId)
    if (!$ownerId) { return 0 }
    $ownerProcess = Get-Process -Id $ownerId -ErrorAction SilentlyContinue
    if (!$ownerProcess) { return 0 }
    if ($ownerProcess.Path -ine $target) { throw 'The active daemon belongs to a different installation.' }
    return $ownerId
}

function Stop-Runtime {
    $daemonId = Get-DaemonId
    if ($daemonId) {
        $hwnd = [CheCore.Deployment]::FindWindowW('CheCore_Daemon_Wnd',[IntPtr]::Zero)
        [uint32]$checkId = 0
        [void][CheCore.Deployment]::GetWindowThreadProcessId($hwnd,[ref]$checkId)
        if ($daemonId -ne $checkId -or
            ![CheCore.Deployment]::PostMessageW($hwnd,0x800D,[IntPtr]::Zero,[IntPtr]::Zero)) {
            throw 'Could not request a graceful shutdown.'
        }
    }
    $until = [DateTime]::UtcNow.AddSeconds(15)
    while (@(Get-RuntimeProcesses).Count) {
        if ([DateTime]::UtcNow -gt $until) { throw 'Runtime is still busy. No process was force-stopped.' }
        Start-Sleep -Milliseconds 150
    }
}

function Start-Runtime {
    if ($task -and $task.State -ne 'Disabled') {
        $readyBy = [DateTime]::UtcNow.AddSeconds(5)
        while ((Get-ScheduledTask -TaskName $taskName -TaskPath '\').State -eq 'Running' -and
               [DateTime]::UtcNow -lt $readyBy) { Start-Sleep -Milliseconds 100 }
        Start-ScheduledTask -TaskName $taskName -TaskPath '\'
    } else {
        Start-Process -FilePath $target -ArgumentList '--elevated' -WorkingDirectory $runtime -WindowStyle Hidden
    }
    $until = [DateTime]::UtcNow.AddSeconds(12)
    do {
        Start-Sleep -Milliseconds 200
        $newId = Get-DaemonId
        if ($newId) { break }
    } while ([DateTime]::UtcNow -lt $until)
    if (!$newId) { throw 'New daemon did not register its window.' }
    Start-Sleep -Milliseconds 3200
    if ((Get-DaemonId) -ne $newId) { throw 'New daemon did not remain active.' }
    $newProcess = Get-Process -Id $newId
    $gfx = @($newProcess.Modules | Where-Object {
        $_.ModuleName -match '^(d2d1|dwrite|d3d\w*|dxgi|dwmapi|windowscodecs|ole32|oleaut32|wbem\w*)\.dll$'
    })
    Write-DeployLog "PID=$newId WS_KiB=$($newProcess.WorkingSet64/1KB) Private_KiB=$($newProcess.PrivateMemorySize64/1KB) Handles=$($newProcess.HandleCount) Graphics=$($gfx.Count)"
}

function Test-HardwareSnapshot([string]$Label) {
    # Opt-in read-only measurements. Never call a setting or flash command here.
    $oldEncoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
        $output = & $target --bench-backend | Out-String
    } finally { [Console]::OutputEncoding = $oldEncoding }
    if ($LASTEXITCODE -ne 0 -or $output -notmatch 'MbColdProbe') { throw "Backend check failed ($Label)" }
    [IO.File]::WriteAllText((Join-Path $backup "$Label.txt"),$output)
    foreach ($text in ($output -split '\r?\n')) {
        if ($text -match '^(MouseColdProbe|MouseWarmPoll|MbColdProbe|MbWarmPoll|FullWarmParallel)') {
            Write-DeployLog "$Label $text"
        }
    }
}

$replaced = $false
$restart = $false
$staged = Join-Path $backup 'incoming.exe'
$previous = Join-Path $backup 'CheCore.exe'
try {
    Write-DeployLog "START $backup"
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
namespace CheCore {
    public static class Deployment {
        // PowerShell converts $null to an empty managed string, which matches
        // only untitled windows. Use an actual null pointer for any title.
        [DllImport("user32.dll", CharSet=CharSet.Unicode, ExactSpelling=true)]
        public static extern IntPtr FindWindowW(string cls, IntPtr name);
        [DllImport("user32.dll")]
        public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint processId);
        [DllImport("user32.dll")]
        public static extern bool PostMessageW(IntPtr hwnd, uint msg, IntPtr w, IntPtr l);
    }
}
'@
    $oldId = Get-DaemonId
    $oldHash = (Get-FileHash -LiteralPath $target).Hash
    Copy-Item -LiteralPath $source -Destination $staged
    Assert-Protected $staged
    if ((Get-FileHash -LiteralPath $staged).Hash -ne $sourceHash) { throw 'Candidate hash changed during staging.' }
    Write-DeployLog "OLD_PID=$oldId OLD_HASH=$oldHash"
    if ($VerifyHardware) { Test-HardwareSnapshot 'before' }
    Stop-Runtime
    $restart = [bool]$oldId
    # The daemon and the panel have flushed pending saves. Back up the final
    # state before replacing anything. Leave the actual JSON files in place.
    $saved = @{}
    foreach ($name in @('CheCore.exe','config.json','bios_baseline.json')) {
        $file = Join-Path $runtime $name
        if (!(Test-Path -LiteralPath $file)) { continue }
        $copy = Join-Path $backup $name
        Copy-Item -LiteralPath $file -Destination $copy
        $saved[$name] = (Get-FileHash -LiteralPath $file).Hash
        if ($saved[$name] -ne (Get-FileHash -LiteralPath $copy).Hash) { throw "Backup mismatch for $name" }
        Write-DeployLog "BACKUP_OK $name"
    }
    if ($saved['CheCore.exe'] -ne $oldHash) { throw 'The runtime was changed by another deployment.' }
    [IO.File]::Replace($staged,$target,(Join-Path $backup 'replace.tmp'))
    $replaced = $true
    Assert-Protected $target
    if ((Get-FileHash -LiteralPath $target).Hash -ne $sourceHash) { throw 'Replacement hash mismatch.' }
    Write-DeployLog "NEW_HASH=$sourceHash"
    Start-Runtime
    if ($VerifyHardware) { Test-HardwareSnapshot 'after' }
    foreach ($name in @('config.json','bios_baseline.json')) {
        if ($saved.ContainsKey($name)) {
            $same = $saved[$name] -eq (Get-FileHash -LiteralPath (Join-Path $runtime $name)).Hash
            Write-DeployLog "UNCHANGED $name=$same"
        }
    }
    if (!(Get-DaemonId)) { throw 'Runtime exited during verification.' }
    Write-DeployLog 'DEPLOY_OK'
    Remove-Item -LiteralPath (Join-Path $backup 'replace.tmp') -Force -ErrorAction SilentlyContinue
} catch {
    $reason = $_.Exception.Message
    Write-DeployLog "DEPLOY_ERROR $reason"
    if ($replaced) {
        Stop-Runtime
        if ((Get-FileHash -LiteralPath $previous).Hash -ne $oldHash) { throw 'Original backup failed verification.' }
        $rollback = Join-Path $backup 'rollback.tmp'
        Copy-Item -LiteralPath $previous -Destination $rollback
        [IO.File]::Replace($rollback,$target,(Join-Path $backup 'failed.exe'))
        Assert-Protected $target
        Write-DeployLog 'OLD_BINARY_RESTORED'
    }
    if ($restart -and !(Get-DaemonId)) { Start-Runtime }
    throw $reason
} finally {
    if ($LogPath -and (Test-Path -LiteralPath $journal)) { Copy-Item -LiteralPath $journal -Destination $LogPath }
}
