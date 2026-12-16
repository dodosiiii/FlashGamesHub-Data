$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$OpenSsl = (Get-Command openssl.exe -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source)
if (-not $OpenSsl -and (Test-Path 'C:\devkitPro\msys2\usr\bin\openssl.exe')) {
    $OpenSsl = 'C:\devkitPro\msys2\usr\bin\openssl.exe'
}
if (-not $OpenSsl) {
    throw 'OpenSSL is required to verify manifest signatures.'
}

$PublicKey = Join-Path $Root 'keys\manifest-signing-public.pem'
$TemporaryDirectory = Join-Path $env:TEMP ("flash-games-hub-signature-tests-$PID")
New-Item -ItemType Directory -Force -Path $TemporaryDirectory | Out-Null
$DecodedSignature = Join-Path $TemporaryDirectory 'signature.bin'
$TamperedManifest = Join-Path $TemporaryDirectory 'tampered.json'

try {
    foreach ($Manifest in @('catalog.json', 'hub.json')) {
        $ReferenceHash = (Get-FileHash -LiteralPath (Join-Path $Root $Manifest) -Algorithm SHA256).Hash
        foreach ($Copy in @("data\$Manifest", "romfs\$Manifest")) {
            $CopyHash = (Get-FileHash -LiteralPath (Join-Path $Root $Copy) -Algorithm SHA256).Hash
            if ($CopyHash -ne $ReferenceHash) {
                throw "$Copy is out of sync with $Manifest."
            }
        }
    }

    foreach ($Manifest in @(
        'catalog.json', 'hub.json',
        'data\catalog.json', 'data\hub.json',
        'romfs\catalog.json', 'romfs\hub.json'
    )) {
        $ManifestPath = Join-Path $Root $Manifest
        $SignaturePath = "$ManifestPath.sig"
        & $OpenSsl base64 -d -A -in $SignaturePath -out $DecodedSignature
        if ($LASTEXITCODE -ne 0) { throw "Could not decode signature for $Manifest." }
        & $OpenSsl dgst -sha256 -verify $PublicKey -signature $DecodedSignature $ManifestPath *> $null
        if ($LASTEXITCODE -ne 0) { throw "Signature verification failed for $Manifest." }
    }

    & $OpenSsl base64 -d -A -in (Join-Path $Root 'catalog.json.sig') -out $DecodedSignature
    if ($LASTEXITCODE -ne 0) { throw 'Could not decode the catalog signature for tamper testing.' }
    Copy-Item -LiteralPath (Join-Path $Root 'catalog.json') -Destination $TamperedManifest -Force
    [System.IO.File]::AppendAllText($TamperedManifest, ' ')
    & $OpenSsl dgst -sha256 -verify $PublicKey -signature $DecodedSignature $TamperedManifest *> $null
    if ($LASTEXITCODE -eq 0) { throw 'A modified manifest unexpectedly passed signature verification.' }

    Write-Output 'All manifest signature tests passed.'
    $global:LASTEXITCODE = 0
}
finally {
    Remove-Item -LiteralPath $TemporaryDirectory -Recurse -Force -ErrorAction SilentlyContinue
}
