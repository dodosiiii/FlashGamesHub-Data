param(
    [Parameter(Mandatory = $true)]
    [string]$Game,
    [switch]$BuildCIA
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

$buildDir = Join-Path $root "build\$Game"
New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
$fontDir = Join-Path $romfs 'fonts'
$fontFiles = @()
if (Test-Path -LiteralPath $fontDir -PathType Container) {
    $fontFiles = @(Get-ChildItem -LiteralPath $fontDir -File |
        Where-Object { $_.Extension -match '^\.(ttf|otf)$' })
}
$fontPackRoot = Join-Path $root 'assets\fonts'
$fontFamilyManifest = Join-Path $fontPackRoot 'font_families.tsv'
$fontAliasManifest = Join-Path $fontPackRoot 'font_aliases.tsv'
$fontPackAvailable = (Test-Path -LiteralPath $fontFamilyManifest -PathType Leaf) -and
    (Test-Path -LiteralPath $fontAliasManifest -PathType Leaf)
$fontFamilyRows = @()
$fontAliasRows = @()
$neededFontFamilies = [System.Collections.Generic.HashSet[string]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
$whitelistPath = Join-Path $buildDir 'font-whitelist.txt'

if ($fontPackAvailable) {
    foreach ($line in [IO.File]::ReadAllLines($fontFamilyManifest, [Text.Encoding]::UTF8)) {
        if (-not $line) { continue }
        $fields = $line.Split("`t")
        if ($fields.Length -ne 2 -or -not $fields[0] -or -not $fields[1]) {
            throw "Entrée invalide dans $fontFamilyManifest : $line"
        }
        $fontFamilyRows += [pscustomobject]@{ Family = $fields[0]; File = $fields[1] }
    }
    foreach ($line in [IO.File]::ReadAllLines($fontAliasManifest, [Text.Encoding]::UTF8)) {
        if (-not $line) { continue }
        $fields = $line.Split("`t")
        if ($fields.Length -ne 2 -or -not $fields[0] -or -not $fields[1]) {
            throw "Entrée invalide dans $fontAliasManifest : $line"
        }
        $fontAliasRows += [pscustomobject]@{ Alias = $fields[0]; Family = $fields[1] }
    }

    $timelineText = [Text.Encoding]::UTF8.GetString(
        [IO.File]::ReadAllBytes((Join-Path $romfs 'timeline.bin')))
    foreach ($family in $fontFamilyRows) {
        if ($timelineText.IndexOf($family.Family, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            [void]$neededFontFamilies.Add($family.Family)
        }
    }
    foreach ($alias in $fontAliasRows) {
        if ($timelineText.IndexOf($alias.Alias, [StringComparison]::OrdinalIgnoreCase) -ge 0) {
            [void]$neededFontFamilies.Add($alias.Family)
        }
    }

}

if ($fontFiles.Count -gt 0 -or $neededFontFamilies.Count -gt 0) {
    if ($fontPackAvailable) {
        $commonCodepoints = [System.Collections.Generic.SortedSet[int]]::new()
        foreach ($cp in ((32..126) + (160..255) + @(0x0152, 0x0153, 0x2013, 0x2014, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2026, 0x20AC, 0x2122))) {
            [void]$commonCodepoints.Add([int]$cp)
        }
        $convertedWhitelist = Join-Path $romfs 'font-whitelist.txt'
        if (Test-Path -LiteralPath $convertedWhitelist -PathType Leaf) {
            $rawTokens = ([IO.File]::ReadAllText($convertedWhitelist, [Text.Encoding]::ASCII)) -split '\s+'
            foreach ($tok in $rawTokens) {
                $parsed = 0
                if ($tok -and [int]::TryParse($tok, [ref]$parsed) -and $parsed -gt 0) {
                    [void]$commonCodepoints.Add($parsed)
                }
            }
        }
        [IO.File]::WriteAllText(
            $whitelistPath, ($commonCodepoints -join ' '), [Text.Encoding]::ASCII)
    }
    New-Item -ItemType Directory -Force -Path $fontDir | Out-Null
    if ($fontPackAvailable) {
        Copy-Item -LiteralPath $fontAliasManifest `
            -Destination (Join-Path $fontDir 'font_aliases.tsv') -Force
    }

    Add-Type -AssemblyName System.Drawing
    $fontCompiler = Join-Path $devkitPro 'tools\bin\mkbcfnt.exe'
    if (-not (Test-Path -LiteralPath $fontCompiler -PathType Leaf)) {
        throw "Convertisseur de polices devkitPro introuvable : $fontCompiler"
    }

    $fontEntries = @()
    foreach ($fontFile in $fontFiles) {
        $collection = New-Object System.Drawing.Text.PrivateFontCollection
        try {
            $collection.AddFontFile($fontFile.FullName)
            $families = @($collection.Families)
            if ($families.Count -ne 1) {
                throw "Impossible d'identifier une famille unique dans $($fontFile.Name)."
            }
            $familyName = $families[0].Name
            $stem = [regex]::Replace($familyName, '[^A-Za-z0-9_-]', '_').Trim('_')
            if (-not $stem) {
                $stem = 'font'
            }
            $stem = $stem.Substring(0, [Math]::Min(64, $stem.Length))
            $fontEntries += [pscustomobject]@{
                File = $fontFile
                Stem = $stem
            }
        } finally {
            $collection.Dispose()
        }
    }

    $duplicateFamily = $fontEntries |
        Group-Object { $_.Stem.ToLowerInvariant() } | Where-Object { $_.Count -gt 1 }
    if ($duplicateFamily) {
        $entries = $duplicateFamily | Select-Object -First 1
        throw "Plusieurs fichiers fournissent la meme famille de police : $($entries.Name). Gardez un seul fichier par famille."
    }
    foreach ($family in $fontFamilyRows) {
        if (-not $neededFontFamilies.Contains($family.Family)) { continue }
        $relativePath = $family.File
        if ($relativePath.Contains('..') -or [IO.Path]::IsPathRooted($relativePath)) {
            throw "Chemin de police hors du pack : $relativePath"
        }
        $source = Join-Path (Join-Path $fontPackRoot 'source') ($relativePath -replace '/', '\')
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            throw "Police source du pack introuvable : $source"
        }
        $stem = [regex]::Replace($family.Family, '[^A-Za-z0-9_-]', '_').Trim('_')
        if (-not $stem) { $stem = 'font' }
        $stem = $stem.Substring(0, [Math]::Min(64, $stem.Length))
        if (-not ($fontEntries | Where-Object { $_.Stem -eq $stem })) {
            $fontEntries += [pscustomobject]@{ File = Get-Item -LiteralPath $source; Stem = $stem }
        }
    }
    foreach ($fontEntry in $fontEntries) {
        foreach ($fontSize in @(12, 20, 30)) {
            $bcfnt = Join-Path $fontDir ($fontEntry.Stem + "_$fontSize.bcfnt")
            if ($fontPackAvailable) {
                & $fontCompiler -s $fontSize -w $whitelistPath `
                    -o $bcfnt $fontEntry.File.FullName
            } else {
                & $fontCompiler -s $fontSize -o $bcfnt $fontEntry.File.FullName
            }
            if ($LASTEXITCODE -ne 0) {
                throw "Conversion BCFNT échouée pour $($fontEntry.File.Name) en taille $fontSize (code $LASTEXITCODE)."
            }
        }
    }
}

# Conversion PNG/JPG -> T3X : la 3DS ne lit que les .t3x
$tex3ds = Join-Path $devkitPro 'tools\bin\tex3ds.exe'
if (-not (Test-Path -LiteralPath $tex3ds -PathType Leaf)) {
    throw "tex3ds introuvable : $tex3ds (installer le groupe 3ds-dev de devkitPro)"
}
$images = @(Get-ChildItem -LiteralPath $romfs -Recurse -File |
    Where-Object { $_.Extension -match '^\.(png|jpg)$' })
$textureFormatManifest = Join-Path $romfs 'rgba8-textures.txt'
$romfsRoot = [IO.Path]::GetFullPath($romfs).TrimEnd('\') + '\'
$textureFormatStamp = Join-Path $buildDir 'rgba8-textures.sha256'
$highQualityTexturePaths = [System.Collections.Generic.HashSet[string]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
if (Test-Path -LiteralPath $textureFormatManifest -PathType Leaf) {
    foreach ($line in [IO.File]::ReadAllLines($textureFormatManifest, [Text.Encoding]::UTF8)) {
        $relativePath = $line.Trim()
        if (-not $relativePath -or $relativePath.StartsWith('#')) { continue }
        if ([IO.Path]::IsPathRooted($relativePath) -or
            $relativePath -match '(^|[\\/])\.\.([\\/]|$)') {
            throw "Chemin de texture RGBA8 hors de romfs : $relativePath"
        }
        $texturePath = [IO.Path]::GetFullPath(
            (Join-Path $romfs ($relativePath -replace '/', '\')))
        if (-not $texturePath.StartsWith($romfsRoot, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Chemin de texture RGBA8 hors de romfs : $relativePath"
        }
        if ([IO.Path]::GetExtension($texturePath) -notmatch '^\.(png|jpg)$' -or
            -not (Test-Path -LiteralPath $texturePath -PathType Leaf)) {
            throw "Texture RGBA8 introuvable ou non-image : $relativePath"
        }
        $normalizedPath = $texturePath.Substring($romfsRoot.Length).Replace('\', '/')
        [void]$highQualityTexturePaths.Add($normalizedPath)
    }
}
$textureFormatSignature = if (Test-Path -LiteralPath $textureFormatManifest -PathType Leaf) {
    (Get-FileHash -LiteralPath $textureFormatManifest -Algorithm SHA256).Hash
} else {
    ''
}
$previousTextureFormatSignature = if (Test-Path -LiteralPath $textureFormatStamp -PathType Leaf) {
    [IO.File]::ReadAllText($textureFormatStamp, [Text.Encoding]::ASCII)
} else {
    ''
}
$textureFormatsChanged = $textureFormatSignature -ne $previousTextureFormatSignature
$converterLastWriteTimeUtc = (Get-Item -LiteralPath $PSCommandPath).LastWriteTimeUtc
if (@($images | Where-Object { $_.Extension -ieq '.png' }).Count -gt 0) {
    Add-Type -AssemblyName System.Drawing
    $drawingAssemblyPath = [System.Drawing.Bitmap].Assembly.Location
    $drawingAssemblyDirectory = Split-Path -Parent $drawingAssemblyPath
    $alphaScanReferences = @($drawingAssemblyPath)
    foreach ($assemblyName in @(
        'System.Drawing.Primitives.dll',
        'System.Private.Windows.GdiPlus.dll',
        'System.Private.Windows.Core.dll')) {
        $assemblyPath = Join-Path $drawingAssemblyDirectory $assemblyName
        if (Test-Path -LiteralPath $assemblyPath -PathType Leaf) {
            $alphaScanReferences += $assemblyPath
        }
    }
    Add-Type -ReferencedAssemblies $alphaScanReferences -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;

public static class Flash3dsBitmapAlphaScan
{
    public static bool IsFullyTransparent(string path)
    {
        using (var source = new Bitmap(path))
        using (var bitmap = new Bitmap(source.Width, source.Height, PixelFormat.Format32bppArgb))
        {
            using (var graphics = Graphics.FromImage(bitmap))
                graphics.DrawImageUnscaled(source, 0, 0);

            var bounds = new Rectangle(0, 0, bitmap.Width, bitmap.Height);
            var data = bitmap.LockBits(bounds, ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
            try
            {
                var row = new byte[bitmap.Width * 4];
                for (int y = 0; y < bitmap.Height; ++y)
                {
                    Marshal.Copy(IntPtr.Add(data.Scan0, y * data.Stride), row, 0, row.Length);
                    for (int alpha = 3; alpha < row.Length; alpha += 4)
                        if (row[alpha] != 0) return false;
                }
                return true;
            }
            finally
            {
                bitmap.UnlockBits(data);
            }
        }
    }
}
'@
}
function Test-FullyTransparentPng([string]$Path) {
    return [Flash3dsBitmapAlphaScan]::IsFullyTransparent($Path)
}

function Get-Tex3dsPowerOfTwo([int]$Value) {
    if ($Value -le 0) { return 1 }
    if ($Value -gt 1024) { return 1024 }
    $power = 1
    while ($power -lt $Value) { $power *= 2 }
    if ($power -gt 1024) { return 1024 }
    return $power
}

function Get-Tex3dsInput([string]$Path) {
    $bitmap = [System.Drawing.Bitmap]::FromFile($Path)
    try {
        $width = $bitmap.Width
        $height = $bitmap.Height
        $widthPowerOfTwo = ($width -gt 0) -and (($width -band ($width - 1)) -eq 0)
        $heightPowerOfTwo = ($height -gt 0) -and (($height -band ($height - 1)) -eq 0)
        if ($width -le 1024 -and $height -le 1024 -and $widthPowerOfTwo -and $heightPowerOfTwo) {
            return $Path
        }

        $targetWidth = Get-Tex3dsPowerOfTwo $width
        $targetHeight = Get-Tex3dsPowerOfTwo $height
        $normalized = [IO.Path]::Combine([IO.Path]::GetTempPath(), ("flash3ds-{0}-{1}x{2}.png" -f ([IO.Path]::GetFileNameWithoutExtension($Path)), $targetWidth, $targetHeight))
        $target = New-Object System.Drawing.Bitmap($targetWidth, $targetHeight, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $graphics = [System.Drawing.Graphics]::FromImage($target)
        try {
            $graphics.Clear([System.Drawing.Color]::Transparent)
            $graphics.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
            $graphics.DrawImage($bitmap, 0, 0, $targetWidth, $targetHeight)
            $target.Save($normalized, [System.Drawing.Imaging.ImageFormat]::Png)
        } finally {
            $graphics.Dispose()
            $target.Dispose()
        }
        return $normalized
    } finally {
        $bitmap.Dispose()
    }
}
$atlasCandidates = [System.Collections.Generic.List[object]]::new()
$individualImages = [System.Collections.Generic.List[object]]::new()
foreach ($image in $images) {
    $relativeImagePath = $image.FullName.Substring($romfsRoot.Length).Replace('\', '/')
    $useRgba8 = $highQualityTexturePaths.Contains($relativeImagePath)
    $isNumericPng = $image.Extension -ieq '.png' -and
        $relativeImagePath -match '^images/(\d+)\.png$' -and
        -not $useRgba8
    if ($isNumericPng) {
        $assetId = [int]$Matches[1]
        $bmp = [System.Drawing.Bitmap]::FromFile($image.FullName)
        try {
            $w = $bmp.Width
            $h = $bmp.Height
        } finally {
            $bmp.Dispose()
        }
        $fullyTransparent = Test-FullyTransparentPng $image.FullName
        if (-not $fullyTransparent -and $w -le 256 -and $h -le 256) {
            $atlasCandidates.Add([pscustomobject]@{
                Image = $image
                AssetId = $assetId
                Area = ($w + 2) * ($h + 2)
            })
            continue
        }
    }
    $individualImages.Add($image)
}

$atlasIndexPath = Join-Path $romfs 'images\atlas_index.tsv'
$atlasIndexLines = [System.Collections.Generic.List[string]]::new()
$atlasId = 0
$atlasBatches = [System.Collections.Generic.List[object]]::new()
$currentBatch = [System.Collections.Generic.List[object]]::new()
$currentArea = 0
$maxAtlasArea = 720000
foreach ($cand in ($atlasCandidates | Sort-Object Area -Descending)) {
    if ($currentBatch.Count -gt 0 -and ($currentArea + $cand.Area -gt $maxAtlasArea -or $currentBatch.Count -ge 128)) {
        $atlasBatches.Add($currentBatch)
        $currentBatch = [System.Collections.Generic.List[object]]::new()
        $currentArea = 0
    }
    $currentBatch.Add($cand)
    $currentArea += $cand.Area
}
if ($currentBatch.Count -gt 0) {
    $atlasBatches.Add($currentBatch)
}

foreach ($batch in $atlasBatches) {
    if ($batch.Count -lt 2) {
        foreach ($item in $batch) { $individualImages.Add($item.Image) }
        continue
    }
    $t3sPath = Join-Path $romfs "images\atlas_$atlasId.t3s"
    $atlasT3xPath = Join-Path $romfs "images\atlas_$atlasId.t3x"
    $t3sLines = [System.Collections.Generic.List[string]]::new()
    $t3sLines.Add('--atlas -f rgba5551 -z auto')
    foreach ($item in $batch) {
        $t3sLines.Add($item.Image.Name)
    }
    [IO.File]::WriteAllLines($t3sPath, $t3sLines, [Text.Encoding]::ASCII)
    & $tex3ds -i $t3sPath -o $atlasT3xPath
    if ($LASTEXITCODE -eq 0 -and (Test-Path -LiteralPath $atlasT3xPath -PathType Leaf)) {
        for ($idx = 0; $idx -lt $batch.Count; $idx++) {
            $atlasIndexLines.Add("$($batch[$idx].AssetId)`t$atlasId`t$idx")
            $oldT3x = [IO.Path]::ChangeExtension($batch[$idx].Image.FullName, '.t3x')
            if (Test-Path -LiteralPath $oldT3x) { Remove-Item -LiteralPath $oldT3x -Force }
        }
        $atlasId++
    } else {
        if (Test-Path -LiteralPath $atlasT3xPath) { Remove-Item -LiteralPath $atlasT3xPath -Force }
        foreach ($item in $batch) { $individualImages.Add($item.Image) }
    }
}
if ($atlasIndexLines.Count -gt 0) {
    [IO.File]::WriteAllLines($atlasIndexPath, $atlasIndexLines, [Text.Encoding]::ASCII)
} elseif (Test-Path -LiteralPath $atlasIndexPath) {
    Remove-Item -LiteralPath $atlasIndexPath -Force
}

foreach ($image in $individualImages) {
    $t3x = [IO.Path]::ChangeExtension($image.FullName, '.t3x')
    $relativeImagePath = $image.FullName.Substring($romfsRoot.Length).Replace('\', '/')
    $useRgba8 = $highQualityTexturePaths.Contains($relativeImagePath)
    $t3xFile = Get-Item -LiteralPath $t3x -ErrorAction SilentlyContinue
    if ($t3xFile -and
        $t3xFile.LastWriteTimeUtc -ge $image.LastWriteTimeUtc -and
        $t3xFile.LastWriteTimeUtc -ge $converterLastWriteTimeUtc -and
        -not $textureFormatsChanged) { continue }
    $fullyTransparent = $image.Extension -ieq '.png' -and
        (Test-FullyTransparentPng $image.FullName)
    if ($fullyTransparent) {
        $textureFormat = 'etc1a4'
    } elseif ($useRgba8) {
        $textureFormat = 'rgba8'
    } elseif ($image.Extension -ieq '.png') {
        $textureFormat = 'rgba5551'
    } else {
        $textureFormat = 'auto-etc1'
    }
    $tex3dsInput = Get-Tex3dsInput $image.FullName
    & $tex3ds -q high -f $textureFormat -o $t3x $tex3dsInput
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $t3x -PathType Leaf)) {
        throw "Conversion T3X impossible pour $($image.FullName) (code $LASTEXITCODE)."
    }
    if ($tex3dsInput -ne $image.FullName -and (Test-Path -LiteralPath $tex3dsInput)) {
        Remove-Item -LiteralPath $tex3dsInput -Force -ErrorAction SilentlyContinue
    }
}
[IO.File]::WriteAllText(
    $textureFormatStamp, $textureFormatSignature, [Text.Encoding]::ASCII)
Write-Host "Textures T3X pretes : $($images.Count) image(s), $atlasId atlas."

# Le runtime 3DS consomme les textures T3X et polices BCFNT, pas les sources.
$stagedRomfs = Join-Path $buildDir 'romfs'
if (Test-Path -LiteralPath $stagedRomfs) {
    Remove-Item -LiteralPath $stagedRomfs -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $stagedRomfs | Out-Null
$excludedExtensions = @('.png', '.jpg', '.ttf', '.otf', '.t3s')
$stagedDirectories = [System.Collections.Generic.HashSet[string]]::new(
    [System.StringComparer]::OrdinalIgnoreCase)
foreach ($asset in Get-ChildItem -LiteralPath $romfs -Recurse -File) {
    if ($excludedExtensions -contains $asset.Extension.ToLowerInvariant()) {
        continue
    }
    $relativePath = $asset.FullName.Substring($romfsRoot.Length)
    $stagedPath = Join-Path $stagedRomfs $relativePath
    $stagedDirectory = Split-Path -Parent $stagedPath
    if ($stagedDirectories.Add($stagedDirectory)) {
        New-Item -ItemType Directory -Force -Path $stagedDirectory | Out-Null
    }
    Copy-Item -LiteralPath $asset.FullName -Destination $stagedPath -Force
}

# Force le reempaquetage pour inclure les ressources 3DS sans leurs sources.
$output3dsx = Join-Path $buildDir "$Game.3dsx"
if (Test-Path -LiteralPath $output3dsx) { Remove-Item -LiteralPath $output3dsx -Force }

$unixRoot = (& $cygpath -u $root).Trim()
$unixBuildDir = (& $cygpath -u $buildDir).Trim()
$unixDevkitPro = (& $cygpath -u $devkitPro).Trim()
$unixDevkitArm = (& $cygpath -u $devkitArm).Trim()
$unixMake = (& $cygpath -u $make).Trim()
$unixStagedRomfs = (& $cygpath -u $stagedRomfs).Trim()
$command = 'cd "$1" && export DEVKITPRO="$2" DEVKITARM="$3" PATH="$3/bin:$PATH" && "$4" --no-print-directory -f ../../Makefile.3ds GAME="$5" ROOT="$6" BUILD_DIR="$1" OUTPUT="$1/$5" DEPSDIR="$1" ROMFS_DIR="$7" CXX="$3/bin/arm-none-eabi-g++" SHELL=/usr/bin/sh'
& $bash -lc $command build $unixBuildDir $unixDevkitPro $unixDevkitArm $unixMake $Game $unixRoot $unixStagedRomfs
if ($LASTEXITCODE -ne 0) {
    throw "Compilation 3DS échouée (code $LASTEXITCODE)."
}

if ($BuildCIA) {
    $icon = Join-Path $gameDir 'icon.png'
    $banner = Join-Path $gameDir 'banner.png'
    $bannerAudio = Join-Path $root 'assets\silence.wav'
    if (-not (Test-Path -LiteralPath $bannerAudio -PathType Leaf)) {
        $parentAudio = Join-Path (Split-Path -Parent $root) 'assets\silence.wav'
        if (Test-Path -LiteralPath $parentAudio -PathType Leaf) {
            $bannerAudio = $parentAudio
        } else {
            # Generate a valid 0.5 s mono 22050 Hz 16-bit PCM silent WAV for bannertool.
            $bannerAudio = Join-Path $buildDir 'silence.wav'
            $sampleRate = 22050
            $numSamples = 11025
            $dataSize = $numSamples * 2
            $fs = [IO.File]::Open($bannerAudio, [IO.FileMode]::Create, [IO.FileAccess]::Write)
            try {
                $bw = New-Object IO.BinaryWriter($fs)
                $bw.Write([Text.Encoding]::ASCII.GetBytes('RIFF'))
                $bw.Write([int](36 + $dataSize))
                $bw.Write([Text.Encoding]::ASCII.GetBytes('WAVEfmt '))
                $bw.Write([int]16)
                $bw.Write([int16]1)
                $bw.Write([int16]1)
                $bw.Write([int32]$sampleRate)
                $bw.Write([int32]($sampleRate * 2))
                $bw.Write([int16]2)
                $bw.Write([int16]16)
                $bw.Write([Text.Encoding]::ASCII.GetBytes('data'))
                $bw.Write([int]$dataSize)
                $bw.Write((New-Object byte[] $dataSize))
                $bw.Flush()
            } finally {
                $fs.Dispose()
            }
        }
    }
    foreach ($asset in @($icon, $banner, $bannerAudio)) {
        if (-not (Test-Path -LiteralPath $asset -PathType Leaf)) {
            throw "Fichier de paquet CIA introuvable : $asset"
        }
    }

    $toolsDir = Join-Path $devkitPro 'tools\bin'
    $bannerTool = Join-Path $toolsDir 'bannertool.exe'
    $makerom = Join-Path $toolsDir 'makerom.exe'
    foreach ($tool in @($bannerTool, $makerom)) {
        if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
            throw "Outil de paquet CIA introuvable : $tool"
        }
    }

    $hashProvider = [Security.Cryptography.SHA256]::Create()
    try {
        $gameHash = [BitConverter]::ToString(
            $hashProvider.ComputeHash(
                [Text.Encoding]::UTF8.GetBytes($Game.ToLowerInvariant())
            )
        ).Replace('-', '')
    } finally {
        $hashProvider.Dispose()
    }
    $productCode = $gameHash.Substring(0, 4)
    $uniqueId = 0xE0000 +
        ([Convert]::ToInt32($gameHash.Substring(4, 4), 16) % 0x1FFF)
    $uniqueIdText = '0x{0:x5}' -f $uniqueId
    $iconOutput = Join-Path $buildDir "$Game.icn"
    $bannerOutput = Join-Path $buildDir "$Game.bnr"
    $rsfTemplate = Join-Path (Split-Path -Parent $root) 'cia.rsf'
    $rsfOutput = Join-Path $buildDir "$Game.rsf"
    $ciaOutput = Join-Path $buildDir "$Game.cia"
    if (-not (Test-Path -LiteralPath $rsfTemplate -PathType Leaf)) {
        throw "Modèle CIA introuvable : $rsfTemplate"
    }

    & $bannerTool makesmdh -s "Flash3DS $Game" `
        -l "Flash3DS runtime game" -p "FlashGamesHub" `
        -i $icon -f visible,nosavebackups -o $iconOutput
    if ($LASTEXITCODE -ne 0 -or
        -not (Test-Path -LiteralPath $iconOutput -PathType Leaf)) {
        throw "Création de l'icône CIA échouée (code $LASTEXITCODE)."
    }
    & $bannerTool makebanner -i $banner -a $bannerAudio -o $bannerOutput
    if ($LASTEXITCODE -ne 0 -or
        -not (Test-Path -LiteralPath $bannerOutput -PathType Leaf)) {
        throw "Création de la bannière CIA échouée (code $LASTEXITCODE)."
    }

    $rsfText = [IO.File]::ReadAllText($rsfTemplate)
    $rsfText = $rsfText.Replace('"Flash Games Hub"', "`"Flash3DS $Game`"")
    $rsfText = $rsfText.Replace('CTR-P-FGHU', "CTR-P-$productCode")
    $rsfText = $rsfText.Replace('0xf64b0', $uniqueIdText)
    [IO.File]::WriteAllText($rsfOutput, $rsfText, [Text.Encoding]::UTF8)

    # RootPath: romfs doit pointer vers les ressources 3DS deja preparees.
    Push-Location $buildDir
    try {
        & $makerom -f cia -o $ciaOutput -target t `
            -elf (Join-Path $buildDir "$Game.elf") `
            -icon $iconOutput -banner $bannerOutput -rsf $rsfOutput
        if ($LASTEXITCODE -ne 0 -or
            -not (Test-Path -LiteralPath $ciaOutput -PathType Leaf)) {
            throw "Compilation CIA échouée (code $LASTEXITCODE)."
        }
    } finally {
        Pop-Location
    }
    Write-Host "CIA prêt : $ciaOutput"
}
