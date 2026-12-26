param(
    [Parameter(Mandatory = $true)]
    [string]$Game,
    [switch]$BuildOnly
)

$ErrorActionPreference = 'Stop'
if ($Game -notmatch '^[a-z0-9][a-z0-9_-]*$') {
    throw 'Le nom du jeu doit contenir seulement a-z, 0-9, _ ou -.'
}

$root = Split-Path -Parent $PSScriptRoot
$gameDir = Join-Path $root "games\$Game"
$romfs = Join-Path $gameDir 'romfs'
foreach ($required in @('main.cpp', 'hooks.cpp', 'romfs\game.ini', 'romfs\timeline.bin')) {
    if (-not (Test-Path -LiteralPath (Join-Path $gameDir $required) -PathType Leaf)) {
        throw "Fichier requis manquant : $(Join-Path $gameDir $required)"
    }
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'Visual Studio Build Tools est requis pour construire le host Windows.'
}
$vsInstall = & $vswhere -latest -products '*' -property installationPath
if (-not $vsInstall) {
    throw 'Aucune installation Visual Studio avec compilateur C++ trouvee.'
}
$vcvars = Join-Path $vsInstall 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars)) {
    throw "Environnement MSVC introuvable : $vcvars"
}

$buildDir = Join-Path $root "build\host\$Game"
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$exe = Join-Path $buildDir "$Game.exe"
$include = Join-Path $root 'runtime\include'
$internalInclude = Join-Path $root 'runtime\src'
$sources = @(
    (Join-Path $root 'runtime\src\runtime.cpp'),
    (Join-Path $root 'runtime\src\avm2_abc.cpp'),
    (Join-Path $root 'runtime\src\avm2_vm.cpp'),
    (Join-Path $root 'runtime\src\avm2_builtins.cpp'),
    (Join-Path $root 'runtime\src\platform_win32.cpp'),
    (Join-Path $gameDir 'main.cpp'),
    (Join-Path $gameDir 'hooks.cpp')
)
$quotedSources = ($sources | ForEach-Object { '"' + $_ + '"' }) -join ' '
$compile = '/nologo /O2 /std:c++17 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS ' +
    '/I"' + $include + '" /I"' + $internalInclude + '" ' +
    '/Fe:"' + $exe + '" ' + $quotedSources + ' /link user32.lib gdi32.lib gdiplus.lib msimg32.lib winmm.lib'
$command = 'call "' + $vcvars + '" >nul && cl.exe ' + $compile

Push-Location $buildDir
try {
    & $env:ComSpec /d /s /c $command
    if ($LASTEXITCODE -ne 0) {
        throw "Compilation du host échouée (code $LASTEXITCODE)."
    }
} finally {
    Pop-Location
}

if ($BuildOnly) {
    Write-Output "Host construit : $exe"
    exit 0
}

New-Item -ItemType Directory -Force -Path (Join-Path $gameDir 'save') | Out-Null
$env:F3D_ROMFS_ROOT = $romfs
$env:F3D_SAVE_ROOT = Join-Path $gameDir 'save'
$env:F3D_FONT_PACK_ROOT = Join-Path $root 'assets\fonts'
& $exe
if ($LASTEXITCODE -ne 0) {
    throw "Le runtime s'est terminé avec le code $LASTEXITCODE."
}
