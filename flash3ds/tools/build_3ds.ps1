param(
    [Parameter(Mandatory = $true)]
    [string]$Game
)

$ErrorActionPreference = 'Stop'
if ($Game -notmatch '^[a-z0-9][a-z0-9_-]*$') {
    throw 'Le nom du jeu doit contenir seulement a-z, 0-9, _ ou -.'
}

$root = Split-Path -Parent $PSScriptRoot
$gameDir = Join-Path $root "games\$Game"
foreach ($required in @('main.cpp', 'hooks.cpp', 'romfs\game.ini', 'romfs\timeline.bin')) {
    if (-not (Test-Path -LiteralPath (Join-Path $gameDir $required) -PathType Leaf)) {
        throw "Fichier requis manquant : $(Join-Path $gameDir $required)"
    }
}

$devkitPro = 'C:\devkitPro'
$devkitArm = Join-Path $devkitPro 'devkitARM'
$bash = Join-Path $devkitPro 'msys2\usr\bin\bash.exe'
$cygpath = Join-Path $devkitPro 'msys2\usr\bin\cygpath.exe'
$make = Join-Path $devkitPro 'msys2\usr\bin\make.exe'
foreach ($tool in @($devkitArm, $bash, $cygpath, $make)) {
    if (-not (Test-Path -LiteralPath $tool)) {
        throw "Outil devkitPro introuvable : $tool"
    }
}

$unixRoot = (& $cygpath -u $root).Trim()
$unixDevkitPro = (& $cygpath -u $devkitPro).Trim()
$unixDevkitArm = (& $cygpath -u $devkitArm).Trim()
$unixMake = (& $cygpath -u $make).Trim()
$command = 'cd "$1" && export DEVKITPRO="$2" DEVKITARM="$3" && make_path="$4" && game="$5" && "$make_path" -f Makefile.3ds GAME="$game"'
& $bash -lc $command build $unixRoot $unixDevkitPro $unixDevkitArm $unixMake $Game
if ($LASTEXITCODE -ne 0) {
    throw "Compilation 3DS échouée (code $LASTEXITCODE)."
}
