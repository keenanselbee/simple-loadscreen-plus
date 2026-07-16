param(
    [string]$OutputPath,
    [switch]$SkipSchemaValidation
)

$ErrorActionPreference = "Stop"

$repo = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$sourceMod = Join-Path $repo "mod"
$rebuildScript = Join-Path $PSScriptRoot "rebuild-fomod.ps1"

function Get-FullPath([string]$Path) {
    return [System.IO.Path]::GetFullPath($Path)
}

function Assert-PathInside([string]$Path, [string]$Root, [string]$Label) {
    $fullPath = Get-FullPath $Path
    $fullRootNoSlash = (Get-FullPath $Root).TrimEnd('\')
    if ($fullPath.Equals($fullRootNoSlash, [System.StringComparison]::OrdinalIgnoreCase)) {
        return
    }

    $fullRoot = $fullRootNoSlash + '\'
    if (-not $fullPath.StartsWith($fullRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "$Label path is outside expected root: $fullPath"
    }
}

function Assert-FileExists([string]$Path, [string]$Label) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "$Label not found: $Path"
    }
}

function Assert-DirectoryExists([string]$Path, [string]$Label) {
    if (-not (Test-Path -LiteralPath $Path -PathType Container)) {
        throw "$Label not found: $Path"
    }
}

function Test-FomodPackage([string]$PackageRoot) {
    $moduleConfig = Join-Path $PackageRoot "fomod\ModuleConfig.xml"
    $infoXml = Join-Path $PackageRoot "fomod\info.xml"
    Assert-FileExists $moduleConfig "ModuleConfig.xml"
    Assert-FileExists $infoXml "info.xml"

    [xml]$xml = Get-Content -LiteralPath $moduleConfig
    $groups = @($xml.config.installSteps.installStep.optionalFileGroups.group)
    $options = @($groups | ForEach-Object { $_.plugins.plugin })
    $conditionalFiles = @($xml.config.conditionalFileInstalls.patterns.pattern.files.file)
    $requiredFiles = @($xml.config.requiredInstallFiles.file)
    $moduleImagePath = $xml.config.moduleImage.path

    if ($groups.Count -ne 5) {
        throw "Expected 5 FOMOD option groups; found $($groups.Count)."
    }
    if ($options.Count -ne 13) {
        throw "Expected 13 FOMOD options; found $($options.Count)."
    }
    if ($conditionalFiles.Count -ne 80) {
        throw "Expected 80 conditional INI patterns; found $($conditionalFiles.Count)."
    }

    $missing = @()
    foreach ($file in @($conditionalFiles + $requiredFiles)) {
        $source = Join-Path $PackageRoot $file.source
        Assert-PathInside $source $PackageRoot "FOMOD source reference"
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            $missing += $file.source
        }
    }
    if ($moduleImagePath) {
        $source = Join-Path $PackageRoot $moduleImagePath
        Assert-PathInside $source $PackageRoot "FOMOD module image reference"
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            $missing += $moduleImagePath
        }
    }

    if ($missing.Count -gt 0) {
        throw "FOMOD references missing files: $((@($missing) | Sort-Object -Unique) -join '; ')"
    }

    Write-Host "[OK] FOMOD package has 5 groups, 13 options, and 80 INI presets."
}

Assert-DirectoryExists $repo "Simple Load+ repo root"
Assert-DirectoryExists $sourceMod "source mod folder"
Assert-FileExists $rebuildScript "FOMOD rebuild script"

if (-not $OutputPath) {
    $OutputPath = Join-Path $repo "Simple Load Plus.zip"
}

$outputZip = Get-FullPath $OutputPath
Assert-PathInside $outputZip $repo "zip output"
if ((Get-FullPath $outputZip).StartsWith(((Get-FullPath $sourceMod).TrimEnd('\') + '\'), [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Zip output cannot be inside the source mod folder: $outputZip"
}

Write-Host "[INFO] Rebuilding Simple Load+ FOMOD..."
$rebuildArgs = @()
if ($SkipSchemaValidation) {
    $rebuildArgs += "-SkipSchemaValidation"
}
& $rebuildScript @rebuildArgs

Test-FomodPackage $sourceMod

if (Test-Path -LiteralPath $outputZip -PathType Leaf) {
    Remove-Item -LiteralPath $outputZip -Force
}

$outputDirectory = Split-Path -Parent $outputZip
if (-not (Test-Path -LiteralPath $outputDirectory -PathType Container)) {
    New-Item -ItemType Directory -Force -Path $outputDirectory | Out-Null
}

$packageItems = Get-ChildItem -LiteralPath $sourceMod -Force | Select-Object -ExpandProperty FullName
Compress-Archive -LiteralPath $packageItems -DestinationPath $outputZip -Force

Write-Host "[OK] Wrote FOMOD archive: $outputZip"
