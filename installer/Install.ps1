$ErrorActionPreference = 'Stop'
$program = Join-Path $env:LOCALAPPDATA 'Programs\Smooth'
$data = Join-Path $env:LOCALAPPDATA 'Smooth'
$source = Join-Path $PSScriptRoot 'program'
$launcher = Join-Path $program 'SmoothBatteries.exe'
$files = @(
    'smooth.exe', 'SmoothBatteries.exe', 'LICENSE',
    'ajazz_power_control\SmoothAjazzBatteryTray.exe', 'ajazz_power_control\config.ini',
    'Razer-Barracuda-X-Power-Comtrol\SmoothRazerBarracudaTray.exe', 'Razer-Barracuda-X-Power-Comtrol\config.ini'
)
foreach ($file in $files) {
    if (!(Test-Path -LiteralPath (Join-Path $source $file) -PathType Leaf)) {
        throw "Missing $file. Extract the entire ZIP and run Install.cmd again."
    }
}
$live = Get-Process -Name smooth,SmoothAjazzBatteryTray,SmoothRazerBarracudaTray -ErrorAction SilentlyContinue
if ($live) { throw 'Close Smooth and its battery widgets before installation.' }
foreach ($file in $files) {
    $to = Join-Path $program $file
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Copy-Item -LiteralPath (Join-Path $source $file) -Destination $to -Force
}
New-Item -ItemType Directory -Force $data | Out-Null
if (!(Test-Path -LiteralPath (Join-Path $data 'config.toml'))) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'defaults.toml') -Destination (Join-Path $data 'config.toml')
}
$ws = New-Object -ComObject WScript.Shell
$desktop = [Environment]::GetFolderPath('DesktopDirectory')
$link = $ws.CreateShortcut((Join-Path $desktop 'Smooth - ON or OFF.lnk'))
$link.TargetPath = $launcher
$link.Arguments = '--toggle'
$link.WorkingDirectory = $program
$link.IconLocation = (Join-Path $program 'smooth.exe') + ',0'
$link.Save()
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
New-ItemProperty -LiteralPath $run -Name 'Smooth' -PropertyType String -Value ('"{0}"' -f $launcher) -Force | Out-Null
Start-Process -FilePath $launcher
