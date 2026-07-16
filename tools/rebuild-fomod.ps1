param(
    [string]$Version,
    [switch]$SkipSchemaValidation
)

$ErrorActionPreference = "Stop"

$repo = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$modRoot = Join-Path $repo "mod"
$fomodRoot = Join-Path $modRoot "fomod"
$iniPresetDir = Join-Path $fomodRoot "files\ini"
$fomodImageDir = Join-Path $fomodRoot "images"
$moduleImageSource = Join-Path $repo "docs\images\nexus-main.png"
$moduleImage = Join-Path $fomodImageDir "nexus-main.png"
$xmakeLua = Join-Path $repo "dev\projects\simple-load-plus\xmake.lua"
$shippedIni = Join-Path $modRoot "SKSE\plugins\simpleloadplus.ini"
$moduleConfig = Join-Path $fomodRoot "ModuleConfig.xml"
$infoXml = Join-Path $fomodRoot "info.xml"
$referenceRoot = Join-Path $repo "reference"
$utf8NoBom = [System.Text.UTF8Encoding]::new($false)

function Get-FullPath([string]$Path) {
    return [System.IO.Path]::GetFullPath($Path)
}

function Assert-PathInside([string]$Path, [string]$Root, [string]$Label) {
    $fullPath = Get-FullPath $Path
    $fullRoot = (Get-FullPath $Root).TrimEnd('\') + '\'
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

function Write-Utf8NoBom([string]$Path, [string]$Text) {
    [System.IO.File]::WriteAllText($Path, $Text, $utf8NoBom)
}

function Get-ProjectVersion([string]$XmakeLuaPath) {
    Assert-FileExists $XmakeLuaPath "xmake.lua"

    $xmakeText = [System.IO.File]::ReadAllText($XmakeLuaPath)
    $matches = [regex]::Matches($xmakeText, "(?m)^set_version\((['""])(?<version>\d+\.\d+\.\d+)\1\)")
    if ($matches.Count -ne 1) {
        throw "Expected exactly one set_version('x.y.z') entry in $XmakeLuaPath; found $($matches.Count)."
    }

    return $matches[0].Groups["version"].Value
}

function Find-ModuleConfigSchema([string]$Root) {
    if (-not (Test-Path -LiteralPath $Root -PathType Container)) {
        return $null
    }

    $schema = Get-ChildItem -LiteralPath $Root -Filter "ModConfig5.0.xsd" -Recurse -File -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if (-not $schema) {
        return $null
    }

    return $schema.FullName
}

function Get-FomodOptions {
    $models = @(
        [ordered]@{
            Flag = "Auto"
            Label = "Auto - Detect Aspect Ratio"
            File = "auto"
            Mode = "Auto"
            Override = "1"
            Recommended = $true
            Description = "Automatically chooses the 16:9 or 21:9 loading screen model based on the current resolution."
        },
        [ordered]@{
            Flag = "Force16x9"
            Label = "Force 16:9"
            File = "force-16x9"
            Mode = "16x9"
            Override = "1"
            Recommended = $false
            Description = "Always uses the 16:9 loading screen model."
        },
        [ordered]@{
            Flag = "Force21x9"
            Label = "Force 21:9 Ultrawide"
            File = "force-21x9"
            Mode = "21x9"
            Override = "1"
            Recommended = $false
            Description = "Always uses the 21:9 ultrawide loading screen model."
        },
        [ordered]@{
            Flag = "Black"
            Label = "Black Screen"
            File = "black"
            Mode = "Black"
            Override = "1"
            Recommended = $false
            Description = "Uses the simple black loading screen model."
        },
        [ordered]@{
            Flag = "KeepExisting"
            Label = "Keep Existing Loading Screens"
            File = "keep-existing-loading-screens"
            Mode = "Auto"
            Override = "0"
            Recommended = $false
            Description = "Leaves vanilla or modded loading screens alone."
        }
    )

    $tips = @(
        [ordered]@{
            Flag = "Remove"
            Label = "Remove Loading Tips"
            File = "remove-tips"
            Value = "1"
            Recommended = $true
            Description = "Removes loading screen tip text."
        },
        [ordered]@{
            Flag = "Keep"
            Label = "Keep Loading Tips"
            File = "keep-tips"
            Value = "0"
            Recommended = $false
            Description = "Leaves loading screen tip text visible."
        }
    )

    $particles = @(
        [ordered]@{
            Flag = "Hide"
            Label = "Hide Loading Particles"
            File = "hide-particles"
            Value = "1"
            Recommended = $true
            Description = "Hides main menu particle effects while the Loading Menu is open."
        },
        [ordered]@{
            Flag = "Keep"
            Label = "Keep Loading Particles"
            File = "keep-particles"
            Value = "0"
            Recommended = $false
            Description = "Leaves loading-menu particle effects alone."
        }
    )

    $pauses = @(
        [ordered]@{
            Flag = "Off"
            Label = "No Load Complete Pause"
            File = "pause-off"
            Value = "0"
            Recommended = $true
            Description = "Closes the loading screen normally when loading finishes."
        },
        [ordered]@{
            Flag = "On"
            Label = "Pause On Load Complete"
            File = "pause-on"
            Value = "1"
            Recommended = $false
            Description = "Keeps a black screen up after loading finishes until a fresh keyboard, mouse, or controller input."
        }
    )

    $inputLocks = @(
        [ordered]@{
            Flag = "On"
            Label = "Lock Loading Screen Input"
            File = "input-lock-on"
            Value = "1"
            Recommended = $true
            Description = "Blocks mouse and controller movement from rotating or moving the loading screen model."
        },
        [ordered]@{
            Flag = "Off"
            Label = "Leave Loading Screen Input Alone"
            File = "input-lock-off"
            Value = "0"
            Recommended = $false
            Description = "Does not filter loading screen mouse or controller movement input."
        }
    )

    return [ordered]@{
        Models = $models
        Tips = $tips
        Particles = $particles
        Pauses = $pauses
        InputLocks = $inputLocks
    }
}

function Set-IniValue([string]$Text, [string]$Key, [string]$Value) {
    $escapedKey = [regex]::Escape($Key)
    $pattern = "(?m)^(\s*$escapedKey\s*=\s*).*$"
    $matches = [regex]::Matches($Text, $pattern)
    if ($matches.Count -ne 1) {
        throw "Expected exactly one '$Key = ...' entry in shipped INI template; found $($matches.Count)."
    }

    return [regex]::Replace($Text, $pattern, "`${1}$Value", 1)
}

function New-IniText([string]$BaseIniText, $Model, $Tip, $Particle, $Pause, $InputLock) {
    $text = $BaseIniText
    $text = Set-IniValue $text "OverrideLoadScreenModel" $Model.Override
    $text = Set-IniValue $text "LoadScreenMode" $Model.Mode
    $text = Set-IniValue $text "DisableTips" $Tip.Value
    $text = Set-IniValue $text "DisableLoadingMenuParticles" $Particle.Value
    $text = Set-IniValue $text "PauseOnLoadComplete" $Pause.Value
    $text = Set-IniValue $text "LockLoadingScreenInput" $InputLock.Value
    return $text
}

function Add-FlagPlugin([System.Text.StringBuilder]$Builder, [string]$Name, [string]$Description, [string]$FlagName, [string]$FlagValue, [bool]$Recommended) {
    $type = if ($Recommended) { "Recommended" } else { "Optional" }
    [void]$Builder.AppendLine("						<plugin name=""$Name"">")
    [void]$Builder.AppendLine("							<description>$Description</description>")
    [void]$Builder.AppendLine("							<conditionFlags>")
    [void]$Builder.AppendLine("								<flag name=""$FlagName"">$FlagValue</flag>")
    [void]$Builder.AppendLine("							</conditionFlags>")
    [void]$Builder.AppendLine("							<typeDescriptor>")
    [void]$Builder.AppendLine("								<type name=""$type"" />")
    [void]$Builder.AppendLine("							</typeDescriptor>")
    [void]$Builder.AppendLine("						</plugin>")
}

function Add-OptionGroup([System.Text.StringBuilder]$Builder, [string]$GroupName, [string]$FlagName, [object[]]$Options) {
    [void]$Builder.AppendLine("				<group name=""$GroupName"" type=""SelectExactlyOne"">")
    [void]$Builder.AppendLine("					<plugins order=""Explicit"">")
    foreach ($option in $Options) {
        Add-FlagPlugin $Builder $option.Label $option.Description $FlagName $option.Flag ([bool]$option.Recommended)
    }
    [void]$Builder.AppendLine("					</plugins>")
    [void]$Builder.AppendLine("				</group>")
}

function New-ConditionalPatterns([string]$IniDirectory, [string]$BaseIniText, $Options) {
    $patterns = [System.Text.StringBuilder]::new()
    $generated = @()

    foreach ($model in $Options.Models) {
        foreach ($tip in $Options.Tips) {
            foreach ($particle in $Options.Particles) {
                foreach ($pause in $Options.Pauses) {
                    foreach ($inputLock in $Options.InputLocks) {
                        $fileName = "$($model.File)-$($tip.File)-$($particle.File)-$($pause.File)-$($inputLock.File).ini"
                        $iniPath = Join-Path $IniDirectory $fileName
                        Write-Utf8NoBom $iniPath (New-IniText $BaseIniText $model $tip $particle $pause $inputLock)
                        $generated += $fileName

                        [void]$patterns.AppendLine("			<pattern>")
                        [void]$patterns.AppendLine("				<dependencies operator=""And"">")
                        [void]$patterns.AppendLine("					<flagDependency flag=""ModelMode"" value=""$($model.Flag)"" />")
                        [void]$patterns.AppendLine("					<flagDependency flag=""Tips"" value=""$($tip.Flag)"" />")
                        [void]$patterns.AppendLine("					<flagDependency flag=""Particles"" value=""$($particle.Flag)"" />")
                        [void]$patterns.AppendLine("					<flagDependency flag=""LoadCompletionPause"" value=""$($pause.Flag)"" />")
                        [void]$patterns.AppendLine("					<flagDependency flag=""InputLock"" value=""$($inputLock.Flag)"" />")
                        [void]$patterns.AppendLine("				</dependencies>")
                        [void]$patterns.AppendLine("				<files>")
                        [void]$patterns.AppendLine("					<file source=""fomod\files\ini\$fileName"" destination=""SKSE\Plugins\simpleloadplus.ini"" priority=""1000"" />")
                        [void]$patterns.AppendLine("				</files>")
                        [void]$patterns.AppendLine("			</pattern>")
                    }
                }
            }
        }
    }

    return [pscustomobject]@{
        Patterns = $patterns.ToString()
        Files = $generated
    }
}

function New-ModuleConfigText($Options, [string]$Patterns) {
    $builder = [System.Text.StringBuilder]::new()
    [void]$builder.AppendLine('<?xml version="1.0" encoding="utf-8"?>')
    [void]$builder.AppendLine('<config xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xsi:noNamespaceSchemaLocation="http://qconsulting.ca/fo3/ModConfig5.0.xsd">')
    [void]$builder.AppendLine("	<moduleName>Simple Load+</moduleName>")
    [void]$builder.AppendLine("	<moduleImage path=""fomod\images\nexus-main.png"" />")
    [void]$builder.AppendLine("	<requiredInstallFiles>")
    [void]$builder.AppendLine("		<file source=""SKSE\Plugins\simpleloadplus.dll"" destination=""SKSE\Plugins\simpleloadplus.dll"" priority=""0"" />")
    [void]$builder.AppendLine("		<file source=""meshes\loadscreen_16x9.nif"" destination=""meshes\loadscreen_16x9.nif"" priority=""0"" />")
    [void]$builder.AppendLine("		<file source=""meshes\loadscreen_21x9.nif"" destination=""meshes\loadscreen_21x9.nif"" priority=""0"" />")
    [void]$builder.AppendLine("		<file source=""meshes\loadscreen_black.nif"" destination=""meshes\loadscreen_black.nif"" priority=""0"" />")
    [void]$builder.AppendLine("		<file source=""textures\interface\loadscreen.dds"" destination=""textures\interface\loadscreen.dds"" priority=""0"" />")
    [void]$builder.AppendLine("		<file source=""textures\interface\loadscreen_black.dds"" destination=""textures\interface\loadscreen_black.dds"" priority=""0"" />")
    [void]$builder.AppendLine("	</requiredInstallFiles>")
    [void]$builder.AppendLine("	<installSteps order=""Explicit"">")
    [void]$builder.AppendLine("		<installStep name=""Configuration Options"">")
    [void]$builder.AppendLine("			<optionalFileGroups order=""Explicit"">")
    Add-OptionGroup $builder "Loading Screen Model" "ModelMode" $Options.Models
    Add-OptionGroup $builder "Loading Tips" "Tips" $Options.Tips
    Add-OptionGroup $builder "Loading Menu Particles" "Particles" $Options.Particles
    Add-OptionGroup $builder "Loading Screen Input" "InputLock" $Options.InputLocks
    Add-OptionGroup $builder "After Loading Completes" "LoadCompletionPause" $Options.Pauses
    [void]$builder.AppendLine("			</optionalFileGroups>")
    [void]$builder.AppendLine("		</installStep>")
    [void]$builder.AppendLine("	</installSteps>")
    [void]$builder.AppendLine("	<conditionalFileInstalls>")
    [void]$builder.AppendLine("		<patterns>")
    [void]$builder.Append($Patterns)
    [void]$builder.AppendLine("		</patterns>")
    [void]$builder.AppendLine("	</conditionalFileInstalls>")
    [void]$builder.AppendLine("</config>")
    return $builder.ToString()
}

function New-InfoXmlText([string]$ModVersion) {
    return @"
<?xml version="1.0" encoding="utf-8"?>
<fomod>
	<Name>Simple Load+</Name>
	<Author>Keenan Selbee</Author>
	<Version MachineVersion="$ModVersion">$ModVersion</Version>
	<Description>Runtime SKSE loading screen replacement and cleanup options with generated INI choices.</Description>
	<Website>https://www.nexusmods.com/skyrimspecialedition/mods/185229</Website>
</fomod>
"@
}

function Test-XmlParse([string]$Path, [string]$Label) {
    $document = [System.Xml.XmlDocument]::new()
    $document.PreserveWhitespace = $true
    $document.Load($Path)
    Write-Host "[OK] $Label parses as XML."
}

function Test-ModuleConfigSchema([string]$XmlPath, [string]$SchemaPath) {
    if ($SkipSchemaValidation) {
        Write-Host "[INFO] Skipping ModuleConfig.xml schema validation by request."
        return
    }

    if (-not $SchemaPath -or -not (Test-Path -LiteralPath $SchemaPath -PathType Leaf)) {
        Write-Host "[INFO] FOMOD schema not found; skipped schema validation."
        return
    }

    $settings = [System.Xml.XmlReaderSettings]::new()
    $settings.ValidationType = [System.Xml.ValidationType]::Schema
    [void]$settings.Schemas.Add("", $SchemaPath)

    $errors = [System.Collections.Generic.List[string]]::new()
    $handler = [System.Xml.Schema.ValidationEventHandler] {
        param($sender, $eventArgs)
        $errors.Add($eventArgs.Message)
    }
    $settings.add_ValidationEventHandler($handler)

    $reader = [System.Xml.XmlReader]::Create($XmlPath, $settings)
    try {
        while ($reader.Read()) {
        }
    } finally {
        $reader.Close()
    }

    if ($errors.Count -gt 0) {
        throw "ModuleConfig.xml failed schema validation: $($errors -join '; ')"
    }

    Write-Host "[OK] ModuleConfig.xml validates against ModConfig5.0.xsd."
}

function Test-FomodReferences([string]$RepoRoot, [string]$ModDirectory, [string]$ModuleConfigPath, [int]$ExpectedPresetCount, [int]$ExpectedOptionCount) {
    [xml]$xml = Get-Content -LiteralPath $ModuleConfigPath

    $groups = @($xml.config.installSteps.installStep.optionalFileGroups.group)
    $options = @($groups | ForEach-Object { $_.plugins.plugin })
    $conditionalFiles = @($xml.config.conditionalFileInstalls.patterns.pattern.files.file)
    $requiredFiles = @($xml.config.requiredInstallFiles.file)
    $moduleImagePath = $xml.config.moduleImage.path

    if ($groups.Count -ne 5) {
        throw "Expected 5 FOMOD option groups; found $($groups.Count)."
    }
    if ($options.Count -ne $ExpectedOptionCount) {
        throw "Expected $ExpectedOptionCount FOMOD options; found $($options.Count)."
    }
    if ($conditionalFiles.Count -ne $ExpectedPresetCount) {
        throw "Expected $ExpectedPresetCount conditional INI patterns; found $($conditionalFiles.Count)."
    }

    $missing = @()
    foreach ($file in $conditionalFiles) {
        $source = Join-Path $ModDirectory $file.source
        Assert-PathInside $source $RepoRoot "conditional source"
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            $missing += $file.source
        }
    }
    foreach ($file in $requiredFiles) {
        $source = Join-Path $ModDirectory $file.source
        Assert-PathInside $source $RepoRoot "required source"
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            $missing += $file.source
        }
    }
    if ($moduleImagePath) {
        $source = Join-Path $ModDirectory $moduleImagePath
        Assert-PathInside $source $RepoRoot "module image source"
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            $missing += $moduleImagePath
        }
    }

    if ($missing.Count -gt 0) {
        throw "FOMOD references missing files: $((@($missing) | Sort-Object -Unique) -join '; ')"
    }

    Write-Host "[OK] Checked $($conditionalFiles.Count) conditional INI references and $($requiredFiles.Count) required files."
}

function Test-RecommendationMatchesShippedIni([string]$ShippedIniPath, [string]$IniDirectory) {
    Assert-FileExists $ShippedIniPath "shipped INI"

    $recommended = Join-Path $IniDirectory "auto-remove-tips-hide-particles-pause-off-input-lock-on.ini"
    Assert-FileExists $recommended "recommended generated INI"

    $shipped = [System.IO.File]::ReadAllText($ShippedIniPath).TrimEnd()
    $generated = [System.IO.File]::ReadAllText($recommended).TrimEnd()
    if ($shipped -ne $generated) {
        Write-Host "[WARN] Recommended generated INI differs from mod\SKSE\plugins\simpleloadplus.ini."
        return
    }

    Write-Host "[OK] Recommended generated INI matches the shipped INI."
}

if ((Get-FullPath (Get-Location).Path) -ne (Get-FullPath $repo)) {
    Set-Location -LiteralPath $repo
}

Assert-DirectoryExists $repo "repo root"
Assert-DirectoryExists $modRoot "mod root"
Assert-FileExists $shippedIni "shipped INI"
Assert-FileExists $moduleImageSource "Nexus main image"
Assert-PathInside $fomodRoot $repo "FOMOD root"
Assert-PathInside $iniPresetDir $repo "FOMOD INI preset directory"
Assert-PathInside $fomodImageDir $repo "FOMOD image directory"
Assert-PathInside $moduleImage $repo "FOMOD module image"
Assert-PathInside $moduleConfig $repo "ModuleConfig.xml"
Assert-PathInside $infoXml $repo "info.xml"

if (-not $Version) {
    $Version = Get-ProjectVersion $xmakeLua
}
if ($Version -notmatch '^\d+\.\d+\.\d+$') {
    throw "Version must use x.y.z format: $Version"
}

New-Item -ItemType Directory -Force -Path $iniPresetDir | Out-Null
New-Item -ItemType Directory -Force -Path $fomodImageDir | Out-Null
$resolvedIniPresetDir = Get-FullPath (Resolve-Path -LiteralPath $iniPresetDir).ProviderPath
$resolvedGeneratedFilesRoot = (Get-FullPath (Join-Path $fomodRoot "files")).TrimEnd('\') + '\'
if (-not $resolvedIniPresetDir.StartsWith($resolvedGeneratedFilesRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to clean unexpected INI preset directory: $resolvedIniPresetDir"
}
Get-ChildItem -LiteralPath $iniPresetDir -Filter "*.ini" -File | ForEach-Object {
    Remove-Item -LiteralPath $_.FullName
}
Copy-Item -LiteralPath $moduleImageSource -Destination $moduleImage -Force

$options = Get-FomodOptions
$expectedPresetCount = $options.Models.Count * $options.Tips.Count * $options.Particles.Count * $options.Pauses.Count * $options.InputLocks.Count
$expectedOptionCount = $options.Models.Count + $options.Tips.Count + $options.Particles.Count + $options.Pauses.Count + $options.InputLocks.Count
$baseIniText = [System.IO.File]::ReadAllText($shippedIni)

$conditional = New-ConditionalPatterns $iniPresetDir $baseIniText $options
if ($conditional.Files.Count -ne $expectedPresetCount) {
    throw "Expected to generate $expectedPresetCount INI presets; generated $($conditional.Files.Count)."
}

Write-Utf8NoBom $moduleConfig (New-ModuleConfigText $options $conditional.Patterns)
Write-Utf8NoBom $infoXml (New-InfoXmlText $Version)

Test-XmlParse $moduleConfig "ModuleConfig.xml"
Test-XmlParse $infoXml "info.xml"
Test-ModuleConfigSchema $moduleConfig (Find-ModuleConfigSchema $referenceRoot)
Test-FomodReferences $repo $modRoot $moduleConfig $expectedPresetCount $expectedOptionCount
Test-RecommendationMatchesShippedIni $shippedIni $iniPresetDir

Write-Host "[OK] Rebuilt FOMOD for Simple Load+ $Version with $expectedPresetCount INI presets."
