param(
    [string]$Game = '1'
)

$ErrorActionPreference = 'Stop'
$Game = $Game.Trim().TrimEnd([char[]]@('\', '/'))
if ($Game -notmatch '^[a-z0-9][a-z0-9_-]*$') {
    throw 'Le nom du jeu doit contenir seulement a-z, 0-9, _ ou -.'
}

$root = Split-Path -Parent $PSScriptRoot
$gameDir = Join-Path $root "games\$Game"
$romfs = Join-Path $gameDir 'romfs'
$exe = Join-Path $root "build\host\$Game\$Game.exe"
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    throw "Host absent : $exe. Construis-le d'abord avec tools\build_host.ps1 -Game $Game -BuildOnly."
}

$log = Join-Path (Split-Path -Parent $exe) 'flash3ds.log'
$saveRoot = Join-Path $gameDir 'save'
New-Item -ItemType Directory -Force -Path $saveRoot | Out-Null
$env:F3D_ROMFS_ROOT = $romfs
$env:F3D_SAVE_ROOT = $saveRoot
$env:F3D_FONT_PACK_ROOT = Join-Path $root 'assets\fonts'
if (Test-Path -LiteralPath $log -PathType Leaf) {
    $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    Move-Item -LiteralPath $log -Destination "$log.$stamp.bak" -Force
}
$launchedAt = [DateTime]::UtcNow
$process = Start-Process -FilePath $exe -WorkingDirectory (Split-Path -Parent $exe) -PassThru
Write-Host "Journal en direct : $log"
Write-Host 'Le journal est aussi enregistre dans ce fichier. Ctrl+C arrete seulement la surveillance.'

while ($true) {
    if ((Test-Path -LiteralPath $log -PathType Leaf) -and
        (Get-Item -LiteralPath $log).LastWriteTimeUtc -ge $launchedAt) {
        Get-Content -LiteralPath $log -Tail 30 -Wait -ErrorAction SilentlyContinue
        break
    }
    if ($process.HasExited) { break }
    Start-Sleep -Milliseconds 100
}
