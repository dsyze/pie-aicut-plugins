<#
.SYNOPSIS
  Downloads official OBS Studio release assets and extracts a minimal headless libobs SDK
  (headers, generated obsconfig.h, obs.lib import library, runtime DLLs, and whitelisted plugins)
  into plugins/pie-recorder/deps/obs-sdk-windows-x64.
#>
param(
  [string]$ObsVersion = "33.0.3",
  [string]$DestDir = (Join-Path $PSScriptRoot "..\deps\obs-sdk-windows-x64"),
  [string]$ZipOut = "",
  [switch]$Force
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

function Invoke-DownloadFile {
  param(
    [string]$Url,
    [string]$OutFile
  )
  if ((Test-Path $OutFile) -and (-not $Force) -and ((Get-Item $OutFile).Length -gt 0)) {
    Write-Host "[fetch-obs-sdk] Using cached: $OutFile"
    return
  }
  Write-Host "[fetch-obs-sdk] Downloading $Url ..."
  $curl = Get-Command curl.exe -ErrorAction SilentlyContinue
  if ($curl) {
    & $curl.Source -fL --retry 3 --retry-delay 2 -o $OutFile $Url
    if ($LASTEXITCODE -ne 0) {
      throw "curl.exe failed downloading $Url (exit $LASTEXITCODE)"
    }
  } else {
    Invoke-WebRequest -Uri $Url -OutFile $OutFile -UseBasicParsing
  }
}

function Find-MsvcTool {
  param([string]$ToolName)
  $cmd = Get-Command $ToolName -ErrorAction SilentlyContinue
  if ($cmd) { return $cmd.Source }

  $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
  if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if ($vsPath) {
      $found = Get-ChildItem -Path (Join-Path $vsPath "VC\Tools\MSVC") -Filter $ToolName -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match "\\Hostx64\\x64\\" } |
        Select-Object -First 1
      if ($found) { return $found.FullName }
    }
  }
  throw "Could not locate $ToolName. Run inside a Visual Studio Developer shell or install MSVC x64 tools."
}

$DepsRoot   = Join-Path $PSScriptRoot "..\deps"
$CacheRoot  = Join-Path $DepsRoot ".cache\$ObsVersion"
$WinZipPath = Join-Path $CacheRoot "OBS-Studio-$ObsVersion-Windows-x64.zip"
$SrcTgzPath = Join-Path $CacheRoot "OBS-Studio-$ObsVersion-Sources.tar.gz"
$WinExtract = Join-Path $CacheRoot "win-extracted"
$SrcExtract = Join-Path $CacheRoot "src-extracted"

New-Item -ItemType Directory -Path $CacheRoot -Force | Out-Null

$WinZipUrl = "https://github.com/obsproject/obs-studio/releases/download/$ObsVersion/OBS-Studio-$ObsVersion-Windows-x64.zip"
$SrcTgzUrl = "https://github.com/obsproject/obs-studio/releases/download/$ObsVersion/OBS-Studio-$ObsVersion-Sources.tar.gz"

Invoke-DownloadFile -Url $WinZipUrl -OutFile $WinZipPath
Invoke-DownloadFile -Url $SrcTgzUrl -OutFile $SrcTgzPath

if ($Force -or -not (Test-Path (Join-Path $WinExtract "bin\64bit\obs.dll"))) {
  if (Test-Path $WinExtract) { Remove-Item $WinExtract -Recurse -Force }
  New-Item -ItemType Directory -Path $WinExtract -Force | Out-Null
  Write-Host "[fetch-obs-sdk] Extracting $WinZipPath ..."
  Expand-Archive -Path $WinZipPath -DestinationPath $WinExtract -Force
}

$HasSrcObsH = Get-ChildItem -Path $SrcExtract -Recurse -Filter "obs.h" -ErrorAction SilentlyContinue | Select-Object -First 1
if ($Force -or -not $HasSrcObsH) {
  if (Test-Path $SrcExtract) { Remove-Item $SrcExtract -Recurse -Force }
  New-Item -ItemType Directory -Path $SrcExtract -Force | Out-Null
  Write-Host "[fetch-obs-sdk] Extracting libobs headers from $SrcTgzPath ..."
  tar -xzf $SrcTgzPath -C $SrcExtract "*/libobs/*.h" "*/libobs/*.hpp"
  if ($LASTEXITCODE -ne 0) {
    throw "tar failed extracting libobs headers from $SrcTgzPath"
  }
}

# Clean & recreate DestDir
if (Test-Path $DestDir) { Remove-Item $DestDir -Recurse -Force }
$DestBin     = Join-Path $DestDir "bin"
$DestLib     = Join-Path $DestDir "lib"
$DestInc     = Join-Path $DestDir "include"
$DestData    = Join-Path $DestDir "data"
$DestPlugins = Join-Path $DestDir "obs-plugins\64bit"

New-Item -ItemType Directory -Path $DestBin, $DestLib, $DestInc, $DestData, $DestPlugins -Force | Out-Null

# 1. Copy minimal runtime DLLs & helper EXEs from bin/64bit (strip Qt6, CEF, UI, scripting)
$ExcludeBinPatterns = @(
  "^Qt6",
  "^obs64",
  "^obs-frontend-api\.dll$",
  "^obs-scripting\.dll$",
  "^lua",
  "^libcef\.dll$",
  "^chrome_elf\.dll$",
  "^libEGL\.dll$",
  "^libGLESv2\.dll$",
  "^vk_swiftshader",
  "^vulkan",
  "^icudtl",
  "^v8_context",
  "^snapshot_blob"
)
$AllowedHelperExes = @(
  "obs-ffmpeg-mux.exe",
  "obs-nvenc-test.exe",
  "obs-qsv-test.exe",
  "obs-amf-test.exe"
)

$SrcBin64 = Join-Path $WinExtract "bin\64bit"
Get-ChildItem -Path $SrcBin64 -File | Where-Object {
  $name = $_.Name
  $isNeeded = ($_.Extension -eq ".dll") -or ($name -in $AllowedHelperExes)
  if (-not $isNeeded) { return $false }
  foreach ($pat in $ExcludeBinPatterns) {
    if ($name -match $pat) { return $false }
  }
  return $true
} | ForEach-Object {
  Copy-Item $_.FullName -Destination (Join-Path $DestBin $_.Name) -Force
}

# 2. Copy ONLY whitelisted OBS plugin modules and their data directories.
#    OBS 33.x uses core/<plugin>/<plugin>.dll + core/<plugin>/data; older releases use obs-plugins/64bit.
$WhitelistedPlugins = @(
  "win-capture",
  "win-dshow",
  "win-wasapi",
  "obs-ffmpeg",
  "obs-x264",
  "obs-nvenc",
  "obs-qsv11",
  "obs-filters",
  "image-source",
  "coreaudio-encoder"
)

foreach ($plg in $WhitelistedPlugins) {
  $coreDll   = Join-Path $WinExtract "core\$plg\$plg.dll"
  $legacyDll = Join-Path $WinExtract "obs-plugins\64bit\$plg.dll"
  $dllPath   = if (Test-Path $coreDll) { $coreDll } elseif (Test-Path $legacyDll) { $legacyDll } else { $null }
  if ($dllPath) {
    Copy-Item $dllPath -Destination (Join-Path $DestPlugins "$plg.dll") -Force
  }

  $coreData   = Join-Path $WinExtract "core\$plg\data"
  $legacyData = Join-Path $WinExtract "data\obs-plugins\$plg"
  $plgDataSrc = if (Test-Path $coreData) { $coreData } elseif (Test-Path $legacyData) { $legacyData } else { $null }
  if ($plgDataSrc) {
    $plgDataDst = Join-Path $DestData "obs-plugins\$plg"
    New-Item -ItemType Directory -Path $plgDataDst -Force | Out-Null
    Copy-Item (Join-Path $plgDataSrc "*") -Destination $plgDataDst -Recurse -Force -Exclude "*.pdb"
  }
}

# Mirror obs-ffmpeg-mux.exe into data/obs-plugins/obs-ffmpeg/ as well as bin/
$MuxBin = Join-Path $DestBin "obs-ffmpeg-mux.exe"
if (Test-Path $MuxBin) {
  $FfmpegDataDir = Join-Path $DestData "obs-plugins\obs-ffmpeg"
  New-Item -ItemType Directory -Path $FfmpegDataDir -Force | Out-Null
  Copy-Item $MuxBin -Destination (Join-Path $FfmpegDataDir "obs-ffmpeg-mux.exe") -Force
}

# 3. Copy core libobs shaders/effect data
$LibobsDataSrc = Join-Path $WinExtract "data\libobs"
if (-not (Test-Path $LibobsDataSrc)) {
  throw "Missing data/libobs in extracted OBS archive!"
}
$LibobsDataDst = Join-Path $DestData "libobs"
New-Item -ItemType Directory -Path $LibobsDataDst -Force | Out-Null
Copy-Item (Join-Path $LibobsDataSrc "*") -Destination $LibobsDataDst -Recurse -Force

# 4. Copy libobs public headers + generate obsconfig.h
$SrcRoot = Get-ChildItem -Path $SrcExtract -Directory | Select-Object -First 1
if (-not $SrcRoot) { throw "Could not find extracted OBS source directory." }
$SrcLibobs = Join-Path $SrcRoot.FullName "libobs"
if (-not (Test-Path (Join-Path $SrcLibobs "obs.h"))) {
  throw "obs.h not found under $SrcLibobs"
}

Get-ChildItem -Path $SrcLibobs -Recurse -File | Where-Object {
  $_.Extension -in @(".h", ".hpp")
} | ForEach-Object {
  $rel = $_.FullName.Substring($SrcLibobs.Length).TrimStart('\', '/')
  $dst = Join-Path $DestInc $rel
  $dstParent = Split-Path -Parent $dst
  if (-not (Test-Path $dstParent)) {
    New-Item -ItemType Directory -Path $dstParent -Force | Out-Null
  }
  Copy-Item $_.FullName -Destination $dst -Force
}

$ObsConfigH = @"
#pragma once

#define OBS_INSTALL_PREFIX ""
#define OBS_DATA_PATH "data"
#define OBS_PLUGIN_PATH "obs-plugins/64bit"
#define OBS_PLUGIN_DESTINATION "obs-plugins/64bit"
#define OBS_RELEASE_CANDIDATE 0
#define OBS_BETA 0
"@
$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText((Join-Path $DestInc "obsconfig.h"), $ObsConfigH, $Utf8NoBom)

# 5. Generate obs.lib from obs.dll using MSVC dumpbin + lib
$ObsDll = Join-Path $DestBin "obs.dll"
if (-not (Test-Path $ObsDll)) {
  throw "obs.dll not found at $ObsDll"
}

$DumpbinExe = Find-MsvcTool -ToolName "dumpbin.exe"
$LibExe     = Find-MsvcTool -ToolName "lib.exe"

Write-Host "[fetch-obs-sdk] Generating obs.def / obs.lib via dumpbin & lib..."
$DumpOutput = & $DumpbinExe /nologo /exports $ObsDll
if ($LASTEXITCODE -ne 0) {
  throw "dumpbin failed on $ObsDll"
}

$Exports = New-Object System.Collections.Generic.List[string]
$Exports.Add("LIBRARY obs")
$Exports.Add("EXPORTS")

$SymbolCount = 0
foreach ($line in $DumpOutput) {
  # Matches standard export rows:
  #     12    B 0001A2B0 obs_startup
  #     13    C 0001A2C0 obs_view_add2 = ...
  if ($line -match "^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]{8}\s+([A-Za-z_@?][A-Za-z0-9_@?$]*)") {
    $sym = $matches[1]
    $Exports.Add("  $sym")
    $SymbolCount++
  }
}

if ($SymbolCount -lt 50) {
  throw "Unexpectedly low symbol count ($SymbolCount) parsed from dumpbin output."
}

$DefPath = Join-Path $DestLib "obs.def"
$LibPath = Join-Path $DestLib "obs.lib"
[System.IO.File]::WriteAllLines($DefPath, $Exports, $Utf8NoBom)

$DefText = [System.IO.File]::ReadAllText($DefPath)
foreach ($reqSym in @("obs_startup", "obs_view_add2", "os_gettime_ns")) {
  if ($DefText -notmatch "\b$reqSym\b") {
    throw "Required symbol '$reqSym' missing from generated obs.def!"
  }
}

& $LibExe /nologo "/def:$DefPath" /machine:x64 "/out:$LibPath"
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $LibPath)) {
  throw "lib.exe failed generating $LibPath"
}

Write-Host "[fetch-obs-sdk] Staged minimal OBS $ObsVersion SDK at: $DestDir"
Write-Host "[fetch-obs-sdk] Exported symbols: $SymbolCount -> $LibPath"

if ($ZipOut) {
  $ZipAbs = if ([System.IO.Path]::IsPathRooted($ZipOut)) { $ZipOut } else { Join-Path (Get-Location) $ZipOut }
  $ZipParent = Split-Path -Parent $ZipAbs
  if ($ZipParent -and -not (Test-Path $ZipParent)) {
    New-Item -ItemType Directory -Path $ZipParent -Force | Out-Null
  }
  if (Test-Path $ZipAbs) { Remove-Item $ZipAbs -Force }
  Compress-Archive -Path (Join-Path $DestDir "*") -DestinationPath $ZipAbs -CompressionLevel Optimal
  $Hash = (Get-FileHash -Path $ZipAbs -Algorithm SHA256).Hash.ToLowerInvariant()
  Write-Host "[fetch-obs-sdk] Created archive: $ZipAbs (SHA256=$Hash)"
}
