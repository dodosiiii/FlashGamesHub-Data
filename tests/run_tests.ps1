$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

$Root = Split-Path -Parent $PSScriptRoot
$Compiler = if ($env:CXX) { $env:CXX } else {
    $Native = Get-Command g++.exe, clang++.exe -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty Source
    if ($Native) { $Native }
    elseif (Test-Path 'C:\devkitPro\msys2\opt\bin\x86_64-w64-mingw32ucrt-g++.exe') {
        'C:\devkitPro\msys2\opt\bin\x86_64-w64-mingw32ucrt-g++.exe'
    }
}
if (-not $Compiler) {
    throw 'A native g++ or clang++ compiler is required to run the PC tests.'
}

$Output = Join-Path $env:TEMP "flash-games-hub-tests-$PID.exe"
$CompilerDirectory = Split-Path -Parent $Compiler
$MsysRuntime = 'C:\devkitPro\msys2\usr\bin'
if ($env:DEVKITPRO -and (Test-Path (Join-Path $env:DEVKITPRO 'msys2\usr\bin'))) {
    $MsysRuntime = Join-Path $env:DEVKITPRO 'msys2\usr\bin'
}
$CompilerRuntime = Join-Path (Split-Path -Parent $CompilerDirectory) 'lib\gcc\x86_64-w64-mingw32ucrt'
if (Test-Path -LiteralPath $CompilerRuntime) {
    $VersionDirectory = Get-ChildItem -LiteralPath $CompilerRuntime -Directory |
        Sort-Object Name -Descending | Select-Object -First 1
    if ($VersionDirectory) { $env:PATH = "$($VersionDirectory.FullName);$env:PATH" }
}
$env:PATH = "$CompilerDirectory;$MsysRuntime;$env:PATH"
try {
    $CompileOutput = & $Compiler -std=c++17 "-I$PSScriptRoot\stubs" "-I$Root\include" `
        -DFLASHGAMESHUB_TEST_PATHS `
        "$Root\source\catalog.cpp" "$Root\source\installed_games.cpp" `
        "$PSScriptRoot\catalog_tests.cpp" -o $Output 2>&1
    $CompileExitCode = $LASTEXITCODE
    if ($CompileOutput) { $CompileOutput | Write-Output }
    if ($CompileExitCode -ne 0) { throw 'Compilation of catalog tests failed.' }
    & $Output (Join-Path $Root 'catalog.json') (Join-Path $Root 'romfs\catalog.json')
    if ($LASTEXITCODE -ne 0) { throw 'Catalog tests failed.' }
    $CompileOutput = & $Compiler -std=c++17 -DFLASHGAMESHUB_TEST_PATHS `
        "-I$Root\include" "$Root\source\save_manager.cpp" `
        "$PSScriptRoot\save_manager_tests.cpp" -o $Output 2>&1
    $CompileExitCode = $LASTEXITCODE
    if ($CompileOutput) { $CompileOutput | Write-Output }
    if ($CompileExitCode -ne 0) { throw 'Compilation of save manager tests failed.' }
    & $Output
    if ($LASTEXITCODE -ne 0) { throw 'Save manager tests failed.' }
    & (Join-Path $PSScriptRoot 'verify_manifest_signatures.ps1')
}
finally {
    if (Test-Path -LiteralPath $Output) { Remove-Item -LiteralPath $Output -Force }
    foreach ($TestDirectory in @('installed-games-test-data', 'save-manager-test-data')) {
        $TestPath = Join-Path $Root $TestDirectory
        if (Test-Path -LiteralPath $TestPath) { Remove-Item -LiteralPath $TestPath -Recurse -Force }
    }
}
