param(
    [Parameter(Mandatory = $true)]
    [string]$Game,
    [string]$Swf = '',
    [ValidateSet('all', 'pc', '3dsx', 'cia')]
    [string]$Target = 'all',
    [switch]$SkipConvert
)

$ErrorActionPreference = 'Stop'
if ($Game -notmatch '^[a-z0-9][a-z0-9_-]*$') {
    throw 'Le nom du jeu doit contenir seulement a-z, 0-9, _ ou -.'
}

$root = Split-Path -Parent $PSScriptRoot
$gameDir = Join-Path $root "games\$Game"
$romfsDir = Join-Path $gameDir 'romfs'
$python = 'python'

Push-Location $root
try {
    if (-not (Test-Path -LiteralPath $gameDir -PathType Container)) {
        Write-Host "[1/4] Creation du projet '$Game'..."
        & $python (Join-Path $root 'tools\new_game.py') $Game
        if ($LASTEXITCODE -ne 0) {
            throw "new_game.py a echoue (code $LASTEXITCODE)."
        }
    } else {
        Write-Host "[1/4] Projet '$Game' deja present."
        $templateDir = Join-Path $root 'template'
        $gameIniPath = Join-Path $gameDir 'game.ini'
        if (-not (Test-Path -LiteralPath $gameIniPath -PathType Leaf)) {
            $iniContent = (Get-Content -LiteralPath (Join-Path $templateDir 'game.ini') -Raw).Replace('id=sample-game', "id=$Game")
            Set-Content -LiteralPath $gameIniPath -Value $iniContent -NoNewline
            Write-Host "  -> game.ini manquant restaure depuis template."
        }
        foreach ($tplFile in @('main.cpp', 'hooks.cpp', 'icon.png', 'banner.png')) {
            $dstFile = Join-Path $gameDir $tplFile
            if (-not (Test-Path -LiteralPath $dstFile -PathType Leaf)) {
                Copy-Item -LiteralPath (Join-Path $templateDir $tplFile) -Destination $dstFile
                Write-Host "  -> $tplFile manquant restaure depuis template."
            }
        }
        New-Item -ItemType Directory -Force -Path $romfsDir | Out-Null
        $romfsIniPath = Join-Path $romfsDir 'game.ini'
        if (-not (Test-Path -LiteralPath $romfsIniPath -PathType Leaf)) {
            Copy-Item -LiteralPath $gameIniPath -Destination $romfsIniPath
        }
    }

    if ($Swf -and -not $SkipConvert) {
        $resolvedSwf = (Resolve-Path -LiteralPath $Swf).Path
        Write-Host "[2/4] Export complet des donnees SWF sur PC -> $romfsDir"
        & $python (Join-Path $root 'tools\swf2f3d.py') $resolvedSwf $romfsDir --font-dir (Join-Path $romfsDir 'fonts')
        if ($LASTEXITCODE -ne 0) {
            throw "swf2f3d.py a echoue (code $LASTEXITCODE)."
        }
        & $python -m tools.analyze_controls $Game $resolvedSwf --apply
        if ($LASTEXITCODE -ne 0) {
            throw "analyze_controls a echoue (code $LASTEXITCODE)."
        }
    } else {
        Write-Host "[2/4] Utilisation des donnees deja exportees dans $romfsDir"
    }

    $distRoot = Join-Path $root "dist\$Game"

    if ($Target -eq 'all' -or $Target -eq 'pc') {
        Write-Host "[3/4] Compilation et fusion de l'emulateur PC hors ligne..."
        & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root 'tools\build_host.ps1') -Game $Game -BuildOnly
        if ($LASTEXITCODE -ne 0) {
            throw "build_host.ps1 a echoue (code $LASTEXITCODE)."
        }

        $pcDist = Join-Path $distRoot 'pc'
        $pcRomfs = Join-Path $pcDist 'romfs'
        $pcSaves = Join-Path $pcDist 'saves'
        $pcAssetsFonts = Join-Path $pcDist 'assets\fonts'

        if (Test-Path -LiteralPath $pcRomfs) {
            Remove-Item -LiteralPath $pcRomfs -Recurse -Force
        }
        New-Item -ItemType Directory -Force -Path $pcDist, $pcRomfs, $pcSaves | Out-Null

        Copy-Item -LiteralPath (Join-Path $root "build\host\$Game\$Game.exe") -Destination (Join-Path $pcDist "$Game.exe") -Force
        Copy-Item -Path (Join-Path $romfsDir '*') -Destination $pcRomfs -Recurse -Force

        $fontPackSrc = Join-Path $root 'assets\fonts'
        if (Test-Path -LiteralPath (Join-Path $fontPackSrc 'font_families.tsv') -PathType Leaf) {
            if (Test-Path -LiteralPath $pcAssetsFonts) {
                Remove-Item -LiteralPath $pcAssetsFonts -Recurse -Force
            }
            New-Item -ItemType Directory -Force -Path $pcAssetsFonts | Out-Null
            Copy-Item -Path (Join-Path $fontPackSrc '*') -Destination $pcAssetsFonts -Recurse -Force
        }
        Write-Host "  -> Package PC pret : $pcDist\$Game.exe"
    } else {
        Write-Host "[3/4] Build PC ignore (Target=$Target)."
    }

    if ($Target -eq 'all' -or $Target -eq '3dsx' -or $Target -eq 'cia') {
        $devkitArm = 'C:\devkitPro\devkitARM'
        if ($Target -eq 'all' -and -not (Test-Path -LiteralPath $devkitArm)) {
            Write-Warning "[4/4] devkitPro introuvable ($devkitArm) : build 3DS (.3dsx/.cia) ignore."
        } else {
            Write-Host "[4/4] Compilation et fusion de l'emulateur 3DS hors ligne..."
            $args3ds = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $root 'tools\build_3ds.ps1'), '-Game', $Game)
            if ($Target -eq 'all' -or $Target -eq 'cia') {
                $args3ds += '-BuildCIA'
            }
            & powershell @args3ds
            if ($LASTEXITCODE -ne 0) {
                throw "build_3ds.ps1 a echoue (code $LASTEXITCODE)."
            }

            $dist3ds = Join-Path $distRoot '3ds'
            New-Item -ItemType Directory -Force -Path $dist3ds | Out-Null
            $built3dsx = Join-Path $root "build\$Game\$Game.3dsx"
            $builtCia = Join-Path $root "build\$Game\$Game.cia"
            if (Test-Path -LiteralPath $built3dsx -PathType Leaf) {
                Copy-Item -LiteralPath $built3dsx -Destination (Join-Path $dist3ds "$Game.3dsx") -Force
                Write-Host "  -> 3DSX hors ligne pret : $dist3ds\$Game.3dsx"
            }
            if (Test-Path -LiteralPath $builtCia -PathType Leaf) {
                Copy-Item -LiteralPath $builtCia -Destination (Join-Path $dist3ds "$Game.cia") -Force
                Write-Host "  -> CIA hors ligne pret  : $dist3ds\$Game.cia"
            }
        }
    } else {
        Write-Host "[4/4] Build 3DS ignore (Target=$Target)."
    }

    New-Item -ItemType Directory -Force -Path $distRoot | Out-Null
    $convReportSrc = Join-Path $romfsDir 'conversion-report.json'
    if (Test-Path -LiteralPath $convReportSrc -PathType Leaf) {
        Copy-Item -LiteralPath $convReportSrc -Destination (Join-Path $distRoot 'conversion-report.json') -Force
    }
    $compatCandidates = @(
        (Join-Path $gameDir 'save\compat-report.sav'),
        (Join-Path $gameDir 'saves\compat-report.sav'),
        (Join-Path $distRoot 'pc\saves\compat-report.sav')
    )
    foreach ($compatSrc in $compatCandidates) {
        if (Test-Path -LiteralPath $compatSrc -PathType Leaf) {
            Copy-Item -LiteralPath $compatSrc -Destination (Join-Path $distRoot 'compat-report.sav') -Force
            Copy-Item -LiteralPath $compatSrc -Destination (Join-Path $distRoot 'compat-report.txt') -Force
            Write-Host "  -> Rapport de compatibilite copie : $distRoot\compat-report.txt"
            break
        }
    }

    Write-Host ""
    Write-Host "=== Export & Fusion termines ==="
    Write-Host "Donnees SWF exposees : $romfsDir"
    Write-Host "Builds hors ligne    : $distRoot"
} finally {
    Pop-Location
}
