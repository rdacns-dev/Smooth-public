param([Parameter(Mandatory=$true)][ValidateSet('Check','Enable','Disable','Restore','Remove')][string]$Mode)
$ErrorActionPreference = 'Stop'
$program = Join-Path $env:LOCALAPPDATA 'Programs\Smooth'
$data = Join-Path $env:LOCALAPPDATA 'Smooth'
$launcher = Join-Path $program 'SmoothBatteries.exe'
$shell = Join-Path $program 'smooth.exe'
$runPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$metaPath = 'HKCU:\Software\Smooth'
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$sid = $identity.User.Value
$taskName = 'Smooth-Startup-' + $sid
$description = 'Smooth startup for user ' + $sid
$backup = Join-Path $data 'startup-before-scheduler.json'
$experiment = Join-Path $data 'startup-experiment-backup\state.json'

function Read-Run {
    if (-not (Test-Path -LiteralPath $runPath)) { return $null }
    $key = Get-Item -LiteralPath $runPath
    if ($key.GetValueNames() -notcontains 'Smooth') { return $null }
    return $key.GetValue('Smooth', $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
}
function Check-Run($value) {
    if ($null -eq $value) { return }
    $allowed = @($launcher, ('"' + $launcher + '"'), $shell, ('"' + $shell + '"'))
    if ($allowed -notcontains $value) { throw 'The existing Smooth startup entry is not recognised. No startup setting was changed.' }
}
function Get-OwnTask {
    $task = Get-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction SilentlyContinue
    if ($task -and ($task.Description -ne $description -or @($task.Actions).Count -ne 1 -or $task.Actions[0].Execute -ne $launcher -or $task.Actions[0].Arguments)) {
        throw 'A task with the Smooth startup name already exists but does not match. No startup setting was changed.'
    }
    return $task
}
function Check-Experiment {
    if (-not (Test-Path -LiteralPath $experiment -PathType Leaf)) { return }
    $old = Get-Content -LiteralPath $experiment -Raw | ConvertFrom-Json
    if ($old.status -in @('active','preparing')) { throw 'A previous Smooth startup experiment is active. Run 3-restore.cmd from the experiment first, then install again.' }
}
function Set-Metadata([bool]$enabled) {
    if (-not (Test-Path -LiteralPath $metaPath)) { New-Item -Path $metaPath -Force | Out-Null }
    New-ItemProperty -LiteralPath $metaPath -Name 'StartupTaskName' -PropertyType String -Value $taskName -Force | Out-Null
    New-ItemProperty -LiteralPath $metaPath -Name 'StartupEnabled' -PropertyType DWord -Value ([int]$enabled) -Force | Out-Null
}
function Snapshot-Metadata {
    $snapshot = @{}
    if (Test-Path -LiteralPath $metaPath) {
        $key = Get-Item -LiteralPath $metaPath
        foreach ($name in @('StartupTaskName','StartupEnabled')) {
            if ($key.GetValueNames() -contains $name) {
                $snapshot[$name] = @{ Value=$key.GetValue($name); Kind=$key.GetValueKind($name).ToString() }
            }
        }
    }
    return $snapshot
}
function Restore-Metadata($snapshot) {
    foreach ($name in @('StartupTaskName','StartupEnabled')) {
        if ($snapshot.ContainsKey($name)) {
            if (-not (Test-Path -LiteralPath $metaPath)) { New-Item -Path $metaPath -Force | Out-Null }
            New-ItemProperty -LiteralPath $metaPath -Name $name -PropertyType $snapshot[$name].Kind -Value $snapshot[$name].Value -Force | Out-Null
        } elseif (Test-Path -LiteralPath $metaPath) {
            Remove-ItemProperty -LiteralPath $metaPath -Name $name -ErrorAction SilentlyContinue
        }
    }
}
function Save-Original($value) {
    if (Test-Path -LiteralPath $backup) {
        $previous = Get-Content -LiteralPath $backup -Raw | ConvertFrom-Json
        if ($previous.version -ne 1 -or $previous.sid -ne $sid -or ($previous.existed -and $previous.kind -notin @('String','ExpandString'))) { throw 'Existing startup backup is invalid. No startup setting was changed.' }
        if ($previous.existed) { Check-Run $previous.value }
        return
    }
    New-Item -ItemType Directory -Force -Path $data | Out-Null
    $kind = if ($null -eq $value) { $null } else { (Get-Item -LiteralPath $runPath).GetValueKind('Smooth').ToString() }
    if ($kind -and $kind -notin @('String','ExpandString')) { throw 'Unsupported startup entry type. No startup setting was changed.' }
    [pscustomobject]@{ version=1; sid=$sid; existed=($null -ne $value); value=$value; kind=$kind } | ConvertTo-Json | Set-Content -LiteralPath $backup -Encoding UTF8
}

switch ($Mode) {
    'Check' {
        Check-Experiment
        Check-Run (Read-Run)
        $null = Get-OwnTask
    }
    'Enable' {
        if (-not (Test-Path -LiteralPath $launcher -PathType Leaf)) { throw 'Smooth launcher not found.' }
        Check-Experiment
        $oldRun = Read-Run
        Check-Run $oldRun
        $task = Get-OwnTask
        Save-Original $oldRun
        $metaBefore = Snapshot-Metadata
        $created = $false
        $wasDisabled = $task -and $task.State -eq 'Disabled'
        try {
            if (-not $task) {
                $action = New-ScheduledTaskAction -Execute $launcher -WorkingDirectory $program
                $trigger = New-ScheduledTaskTrigger -AtLogOn -User $identity.Name
                $principal = New-ScheduledTaskPrincipal -UserId $identity.Name -LogonType Interactive -RunLevel Limited
                $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable -ExecutionTimeLimit ([TimeSpan]::Zero)
                Register-ScheduledTask -TaskName $taskName -TaskPath '\' -Description $description -Action $action -Trigger $trigger -Principal $principal -Settings $settings | Out-Null
                $created = $true
            } elseif ($wasDisabled) { Enable-ScheduledTask -TaskName $taskName -TaskPath '\' | Out-Null }
            $verified = Get-OwnTask
            if (-not $verified -or $verified.State -eq 'Disabled') { throw 'The Smooth startup task could not be verified.' }
            if ((Read-Run) -cne $oldRun) { throw 'The Smooth startup entry changed while configuring the task.' }
            Set-Metadata $true
            if ($null -ne $oldRun) { Remove-ItemProperty -LiteralPath $runPath -Name 'Smooth' }
        } catch {
            if ($created) { Unregister-ScheduledTask -TaskName $taskName -TaskPath '\' -Confirm:$false -ErrorAction SilentlyContinue }
            elseif ($wasDisabled) { Disable-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction SilentlyContinue | Out-Null }
            Restore-Metadata $metaBefore
            throw
        }
    }
    'Disable' {
        Check-Experiment
        $oldRun = Read-Run
        Check-Run $oldRun
        $task = Get-OwnTask
        $wasEnabled = $task -and $task.State -ne 'Disabled'
        $oldKind = if ($null -eq $oldRun) { $null } else { (Get-Item -LiteralPath $runPath).GetValueKind('Smooth').ToString() }
        $metaBefore = Snapshot-Metadata
        try {
            if ($wasEnabled) { Disable-ScheduledTask -TaskName $taskName -TaskPath '\' | Out-Null }
            if ($null -ne $oldRun) { Remove-ItemProperty -LiteralPath $runPath -Name 'Smooth' }
            Set-Metadata $false
        } catch {
            if ($null -ne $oldRun -and $null -eq (Read-Run)) { New-ItemProperty -LiteralPath $runPath -Name 'Smooth' -PropertyType $oldKind -Value $oldRun -Force | Out-Null }
            if ($wasEnabled) { Enable-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction SilentlyContinue | Out-Null }
            Restore-Metadata $metaBefore
            throw
        }
    }
    'Restore' {
        if (-not (Test-Path -LiteralPath $backup -PathType Leaf)) { throw 'Original startup backup not found.' }
        $old = Get-Content -LiteralPath $backup -Raw | ConvertFrom-Json
        if ($old.version -ne 1 -or $old.sid -ne $sid -or ($old.existed -and $old.kind -notin @('String','ExpandString'))) { throw 'Original startup backup is invalid.' }
        Check-Experiment
        $task = Get-OwnTask
        $current = Read-Run
        Check-Run $current
        if ($old.existed) {
            if (-not (Test-Path -LiteralPath $runPath)) { New-Item -Path $runPath -Force | Out-Null }
            New-ItemProperty -LiteralPath $runPath -Name 'Smooth' -PropertyType $old.kind -Value $old.value -Force | Out-Null
        }
        elseif ($null -ne $current) { Remove-ItemProperty -LiteralPath $runPath -Name 'Smooth' }
        if ($task) { Unregister-ScheduledTask -TaskName $taskName -TaskPath '\' -Confirm:$false }
        if (Test-Path -LiteralPath $metaPath) {
            Remove-ItemProperty -LiteralPath $metaPath -Name 'StartupTaskName' -ErrorAction SilentlyContinue
            Remove-ItemProperty -LiteralPath $metaPath -Name 'StartupEnabled' -ErrorAction SilentlyContinue
        }
    }
    'Remove' {
        Check-Experiment
        $task = Get-OwnTask
        $current = Read-Run
        Check-Run $current
        if ($task) { Unregister-ScheduledTask -TaskName $taskName -TaskPath '\' -Confirm:$false }
        if ($null -ne $current) { Remove-ItemProperty -LiteralPath $runPath -Name 'Smooth' }
        if (Test-Path -LiteralPath $metaPath) {
            Remove-ItemProperty -LiteralPath $metaPath -Name 'StartupTaskName' -ErrorAction SilentlyContinue
            Remove-ItemProperty -LiteralPath $metaPath -Name 'StartupEnabled' -ErrorAction SilentlyContinue
        }
    }
}
