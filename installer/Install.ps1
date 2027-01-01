$ErrorActionPreference = 'Stop'
$program = Join-Path $env:LOCALAPPDATA 'Programs\Smooth'
$data = Join-Path $env:LOCALAPPDATA 'Smooth'
$source = Join-Path $PSScriptRoot 'program'
$launcher = Join-Path $program 'SmoothBatteries.exe'
$shell = Join-Path $program 'smooth.exe'
$files = @(
    'smooth.exe', 'SmoothBatteries.exe', 'startup.ps1', 'create_event.py', 'LICENSE',
    'ajazz_power_control\SmoothAjazzBatteryTray.exe', 'ajazz_power_control\config.ini',
    'Razer-Barracuda-X-Power-Comtrol\SmoothRazerBarracudaTray.exe', 'Razer-Barracuda-X-Power-Comtrol\config.ini'
)
Write-Host 'Проверяю файлы и настройки Smooth...'
foreach ($file in $files) {
    if (-not (Test-Path -LiteralPath (Join-Path $source $file) -PathType Leaf)) {
        throw "Missing $file. Extract the entire ZIP and run Install.cmd again."
    }
}
if (-not (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'defaults.toml') -PathType Leaf)) { throw 'Missing defaults.toml. Extract the entire ZIP.' }
& (Join-Path $source 'startup.ps1') -Mode Check

if (-not ('SmoothInstallerWindows' -as [type])) { Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class SmoothInstallerWindows {
    [DllImport("user32.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)] private static extern IntPtr FindWindowW(string cls, string name);
    public static IntPtr FindByClass(string cls) { return FindWindowW(cls, null); }
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll", ExactSpelling=true, SetLastError=true)] public static extern IntPtr SendMessageTimeoutW(IntPtr h, uint msg, IntPtr wp, IntPtr lp, uint flags, uint timeout, out IntPtr result);
}
'@
}
function Owned-Processes {
    $paths = @($shell, (Join-Path $program 'ajazz_power_control\SmoothAjazzBatteryTray.exe'), (Join-Path $program 'Razer-Barracuda-X-Power-Comtrol\SmoothRazerBarracudaTray.exe'))
    @(Get-Process -Name smooth,SmoothAjazzBatteryTray,SmoothRazerBarracudaTray -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $paths -contains $_.Path })
}
$script:attemptedQuit = $false
function Stop-InstalledSmooth {
    $other = @(Get-Process -Name smooth -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path -ne $shell })
    if ($other.Count -gt 0) { throw 'Another copy of Smooth is running. Close that copy and retry.' }
    $running = @(Get-Process -Name smooth -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $shell })
    if ($running.Count -gt 0) {
        $script:attemptedQuit = $true
        $quit = Start-Process -FilePath $shell -ArgumentList '--quit' -PassThru
        if (-not $quit.WaitForExit(15000)) { throw 'Smooth did not exit. No files were replaced.' }
    }
    $widgets = @(
        @{ Class='SmoothAjazzBatteryTrayWindow'; Path=(Join-Path $program 'ajazz_power_control\SmoothAjazzBatteryTray.exe') },
        @{ Class='SmoothRazerBarracudaTrayWindow'; Path=(Join-Path $program 'Razer-Barracuda-X-Power-Comtrol\SmoothRazerBarracudaTray.exe') }
    )
    foreach ($widget in $widgets) {
        $h = [SmoothInstallerWindows]::FindByClass($widget.Class)
        if ($h -eq [IntPtr]::Zero) { continue }
        [uint32]$owner = 0
        $null = [SmoothInstallerWindows]::GetWindowThreadProcessId($h, [ref]$owner)
        $process = Get-Process -Id $owner -ErrorAction SilentlyContinue
        if (-not $process -or $process.Path -ne $widget.Path) { throw 'A battery widget belongs to another installation. Close it and retry.' }
        $result = [IntPtr]::Zero
        if ([SmoothInstallerWindows]::SendMessageTimeoutW($h, 0x10, [IntPtr]::Zero, [IntPtr]::Zero, 2, 3000, [ref]$result) -eq [IntPtr]::Zero) { throw 'A Smooth battery widget did not close.' }
    }
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    do {
        if (@(Owned-Processes).Count -eq 0) { return }
        Start-Sleep -Milliseconds 250
    } while ([DateTime]::UtcNow -lt $deadline)
    throw 'Smooth or its battery widgets are still running. No files were replaced.'
}

Write-Host 'Закрываю предыдущую версию и её виджеты...'
try { Stop-InstalledSmooth } catch {
    if ($script:attemptedQuit -and (Test-Path -LiteralPath $launcher -PathType Leaf)) { Start-Process -FilePath $launcher -ErrorAction SilentlyContinue }
    throw
}
$backup = Join-Path $data ('install-backups\' + [DateTime]::Now.ToString('yyyyMMdd-HHmmssfff') + '-' + [guid]::NewGuid().ToString('N').Substring(0,8))
$changed = New-Object System.Collections.Generic.List[object]
Write-Host 'Сохраняю прежние файлы и устанавливаю новую версию...'
try {
    foreach ($file in $files) {
        $from = Join-Path $source $file
        $to = Join-Path $program $file
        if ($file.EndsWith('config.ini') -and (Test-Path -LiteralPath $to -PathType Leaf)) { continue }
        $existed = Test-Path -LiteralPath $to -PathType Leaf
        if ($existed -and (Get-FileHash -LiteralPath $from).Hash -eq (Get-FileHash -LiteralPath $to).Hash) { continue }
        $saved = Join-Path $backup $file
        if ($existed) {
            New-Item -ItemType Directory -Force -Path (Split-Path $saved) | Out-Null
            Copy-Item -LiteralPath $to -Destination $saved
            if ((Get-FileHash -LiteralPath $to).Hash -ne (Get-FileHash -LiteralPath $saved).Hash) { throw "Backup verification failed for $file." }
        }
        New-Item -ItemType Directory -Force -Path (Split-Path $to) | Out-Null
        $changed.Add([pscustomobject]@{Path=$to; Backup=$saved; Existed=$existed})
        Copy-Item -LiteralPath $from -Destination $to -Force
    }
    New-Item -ItemType Directory -Force -Path $data | Out-Null
    if (-not (Test-Path -LiteralPath (Join-Path $data 'config.toml'))) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'defaults.toml') -Destination (Join-Path $data 'config.toml')
    }
    $ws = New-Object -ComObject WScript.Shell
    $desktop = [Environment]::GetFolderPath('DesktopDirectory')
    $shortcut = Join-Path $desktop 'Smooth - ON or OFF.lnk'
    if (-not (Test-Path -LiteralPath $shortcut)) {
        $link = $ws.CreateShortcut($shortcut)
        $link.TargetPath = $launcher
        $link.Arguments = '--toggle'
        $link.WorkingDirectory = $program
        $link.IconLocation = (Join-Path $program 'smooth.exe') + ',0'
        $link.Save()
    }
    Write-Host 'Настраиваю автозапуск...'
    & (Join-Path $program 'startup.ps1') -Mode Enable
} catch {
    $reason = $_.Exception.Message
    for ($i = $changed.Count - 1; $i -ge 0; $i--) {
        $item = $changed[$i]
        if ($item.Existed) { Copy-Item -LiteralPath $item.Backup -Destination $item.Path -Force }
        elseif (Test-Path -LiteralPath $item.Path -PathType Leaf) { Remove-Item -LiteralPath $item.Path -Force }
    }
    if (Test-Path -LiteralPath $launcher -PathType Leaf) { Start-Process -FilePath $launcher -ErrorAction SilentlyContinue }
    throw $reason
}
Start-Process -FilePath $launcher
Write-Host 'Готово. Smooth установлен, автозапуск настроен.'
