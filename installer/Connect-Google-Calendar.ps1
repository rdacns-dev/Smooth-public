param(
    [Parameter(Mandatory=$true)][string]$CalendarProject,
    [Parameter(Mandatory=$true)][string]$VaultFile
)
$ErrorActionPreference = 'Stop'
$project = (Resolve-Path -LiteralPath $CalendarProject).ProviderPath
$vault = (Resolve-Path -LiteralPath $VaultFile).ProviderPath
if (-not (Test-Path -LiteralPath (Join-Path $project 'calendar_bot\vault.py') -PathType Leaf)) {
    throw 'Calendar project vault.py not found.'
}
if (-not (Test-Path -LiteralPath $vault -PathType Leaf)) { throw 'Calendar vault not found.' }
$python = (Get-Command python.exe -CommandType Application | Select-Object -First 1).Source
$data = Join-Path $env:LOCALAPPDATA 'Smooth'
New-Item -ItemType Directory -Force $data | Out-Null
$json = @{ python=$python; project=$project; vault=$vault } | ConvertTo-Json
[IO.File]::WriteAllText((Join-Path $data 'google-calendar-local.json'), $json, [Text.UTF8Encoding]::new($false))
Write-Host 'Google Calendar connection saved. Reopen the Smooth calendar.'
