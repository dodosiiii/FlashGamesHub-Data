param(
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]] $BuildArguments
)

$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$DevkitProPath = 'C:\devkitPro'
$DevkitArmPath = Join-Path $DevkitProPath 'devkitARM'
$MakePath = Join-Path $DevkitProPath 'msys2\usr\bin\make.exe'
$BashPath = Join-Path $DevkitProPath 'msys2\usr\bin\bash.exe'
$CygpathPath = Join-Path $DevkitProPath 'msys2\usr\bin\cygpath.exe'
$DataPath = Join-Path $ProjectRoot 'data'
$RomfsPath = Join-Path $ProjectRoot 'romfs'

if (-not (Test-Path -LiteralPath $DevkitArmPath)) {
    throw "devkitARM introuvable : $DevkitArmPath"
}
if (-not (Test-Path -LiteralPath $MakePath)) {
    throw "make introuvable : $MakePath"
}
if (-not (Test-Path -LiteralPath $BashPath) -or -not (Test-Path -LiteralPath $CygpathPath)) {
    throw 'Les outils Bash et cygpath de devkitPro sont requis pour compiler.'
}
if (-not (Test-Path -LiteralPath $DataPath)) {
    throw "Depot de donnees introuvable : $DataPath"
}

New-Item -ItemType Directory -Force -Path $RomfsPath | Out-Null
Copy-Item -LiteralPath (Join-Path $DataPath 'catalog.json') -Destination (Join-Path $RomfsPath 'catalog.json') -Force
Copy-Item -LiteralPath (Join-Path $DataPath 'hub.json') -Destination (Join-Path $RomfsPath 'hub.json') -Force
Copy-Item -LiteralPath (Join-Path $DataPath 'catalog.json.sig') -Destination (Join-Path $RomfsPath 'catalog.json.sig') -Force
Copy-Item -LiteralPath (Join-Path $DataPath 'hub.json.sig') -Destination (Join-Path $RomfsPath 'hub.json.sig') -Force
Copy-Item -LiteralPath (Join-Path $ProjectRoot 'keys\manifest-signing-public.pem') -Destination (Join-Path $RomfsPath 'catalog-signing-public.pem') -Force
$CoversSource = Join-Path $DataPath 'covers'
if (Test-Path -LiteralPath $CoversSource) {
    $CoversDestination = Join-Path $RomfsPath 'data\covers'
    New-Item -ItemType Directory -Force -Path $CoversDestination | Out-Null
    Copy-Item -Path (Join-Path $CoversSource '*.t3x') -Destination $CoversDestination -Force
}
Copy-Item -LiteralPath (Join-Path $DataPath 'catalog.json') -Destination (Join-Path $ProjectRoot 'catalog.json') -Force
Copy-Item -LiteralPath (Join-Path $DataPath 'hub.json') -Destination (Join-Path $ProjectRoot 'hub.json') -Force

$RootCertificates = Get-ChildItem -Path 'Cert:\LocalMachine\Root' -ErrorAction Stop
if ($RootCertificates.Count -eq 0) {
    throw 'Aucun certificat racine de confiance trouve sur cette machine.'
}
$PemBundle = [System.Text.StringBuilder]::new()
foreach ($Certificate in $RootCertificates) {
    [void]$PemBundle.AppendLine('-----BEGIN CERTIFICATE-----')
    $Base64Certificate = [Convert]::ToBase64String($Certificate.RawData)
    for ($Offset = 0; $Offset -lt $Base64Certificate.Length; $Offset += 64) {
        $LineLength = [Math]::Min(64, $Base64Certificate.Length - $Offset)
        [void]$PemBundle.AppendLine($Base64Certificate.Substring($Offset, $LineLength))
    }
    [void]$PemBundle.AppendLine('-----END CERTIFICATE-----')
    [void]$PemBundle.AppendLine()
}
$CaBundlePath = Join-Path $RomfsPath 'ca-bundle.pem'
[System.IO.File]::WriteAllText($CaBundlePath, $PemBundle.ToString(), [System.Text.Encoding]::ASCII)

$env:DEVKITPRO = $DevkitProPath
$env:DEVKITARM = $DevkitArmPath
$UnixProjectRoot = (& $CygpathPath -u $ProjectRoot).Trim()
$UnixDevkitProPath = (& $CygpathPath -u $DevkitProPath).Trim()
$UnixDevkitArmPath = (& $CygpathPath -u $DevkitArmPath).Trim()
$UnixMakePath = (& $CygpathPath -u $MakePath).Trim()
$BuildCommand = 'cd "$1" && export DEVKITPRO="$2" DEVKITARM="$3" && make_path="$4" && shift 4 && "$make_path" "$@"'
& $BashPath -lc $BuildCommand build $UnixProjectRoot $UnixDevkitProPath $UnixDevkitArmPath $UnixMakePath @BuildArguments
exit $LASTEXITCODE
