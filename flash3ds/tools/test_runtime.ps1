$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'Visual Studio Build Tools est requis pour tester le runtime.'
}
$vsInstall = & $vswhere -latest -products '*' -property installationPath
if (-not $vsInstall) {
    throw 'Aucune installation Visual Studio avec compilateur C++ trouvee.'
}
$vcvars = Join-Path $vsInstall 'VC\Auxiliary\Build\vcvars64.bat'
$buildDir = Join-Path $root 'build\tests\runtime'
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$exe = Join-Path $buildDir 'runtime-core-test.exe'
$inputExe = Join-Path $buildDir 'platform-win32-input-test.exe'
$sources = @(
    (Join-Path $root 'runtime\src\runtime.cpp'),
    (Join-Path $root 'tests\runtime_core_test.cpp')
)
$inputSources = @(
    (Join-Path $root 'runtime\src\platform_win32.cpp'),
    (Join-Path $root 'tests\platform_win32_input_test.cpp')
)
$quotedSources = ($sources | ForEach-Object { '"' + $_ + '"' }) -join ' '
$quotedInputSources = ($inputSources | ForEach-Object { '"' + $_ + '"' }) -join ' '
$include = Join-Path $root 'runtime\include'
$internalInclude = Join-Path $root 'runtime\src'
$command = 'call "' + $vcvars + '" >nul && cl.exe /nologo /std:c++17 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"' +
    $include + '" /I"' + $internalInclude + '" /Fe:"' + $exe + '" ' +
    $quotedSources
$inputCommand = 'call "' + $vcvars + '" >nul && cl.exe /nologo /std:c++17 /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"' +
    $include + '" /I"' + $internalInclude + '" /Fe:"' + $inputExe + '" ' +
    $quotedInputSources + ' /link user32.lib gdi32.lib gdiplus.lib msimg32.lib winmm.lib'
Push-Location $buildDir
try {
    & $env:ComSpec /d /s /c $command
    if ($LASTEXITCODE -ne 0) {
        throw "Compilation du test runtime echouee (code $LASTEXITCODE)."
    }
    & $exe
    if ($LASTEXITCODE -ne 0) {
        throw "Test runtime echoue (code $LASTEXITCODE)."
    }
    & $exe --headless-input (Join-Path $root 'games')
    if ($LASTEXITCODE -ne 0) {
        throw "Playback headless des entrees echoue (code $LASTEXITCODE)."
    }
    $compatSummary = Join-Path $buildDir 'compat-summary.tsv'
    if (-not (Test-Path -LiteralPath $compatSummary)) {
        throw 'Le rapport agrege de compatibilite est absent.'
    }
    $compatRows = @(Import-Csv -LiteralPath $compatSummary -Delimiter "`t")
    $expectedGames = @('age-of-war', 'corpus-game1', 'corpus-game10', 'engine-smoke', 'test-rectangle', 'swf10')
    foreach ($game in $expectedGames) {
        if (-not ($compatRows.game -contains $game)) {
            throw "Le rapport agrege ne contient pas le profil $game."
        }
    }
    foreach ($row in $compatRows) {
        if ($row.count -notmatch '^\d+$' -or [string]::IsNullOrWhiteSpace($row.api)) {
            throw "Ligne invalide dans le rapport agrege pour $($row.game)."
        }
    }
    & $env:ComSpec /d /s /c $inputCommand
    if ($LASTEXITCODE -ne 0) {
        throw "Compilation du test d'entree Win32 echouee (code $LASTEXITCODE)."
    }
    & $inputExe
    if ($LASTEXITCODE -ne 0) {
        throw "Test d'entree Win32 echoue (code $LASTEXITCODE)."
    }
} finally {
    Pop-Location
}
