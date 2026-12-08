<#
.SYNOPSIS
  Packages built pie-recorder + minimal libobs runtime into a release archive and computes SHA-256.
#>
param(
  [string]$BuildDir = (Join-Path $PSScriptRoot "..\build\windows-x64"),
  [string]$ObsSdkDir = (Join-Path $PSScriptRoot "..\deps\obs-sdk-windows-x64"),
  [string]$DistDir = (Join-Path $PSScriptRoot "..\dist"),
  [string]$Version = "0.1.0-alpha.1",
  [string]$OutArchiveName = ""
)

$ErrorActionPreference = "Stop"

$StageDir = Join-Path $DistDir "pie-recorder-windows-x64"
$ArchiveFile = if ($OutArchiveName) { $OutArchiveName } else { "pie-recorder-windows-x64-$Version.zip" }
$ZipPath = Join-Path $DistDir $ArchiveFile

if (Test-Path $StageDir) { Remove-Item $StageDir -Recurse -Force }
New-Item -ItemType Directory -Path (Join-Path $StageDir "bin") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $StageDir "data") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $StageDir "obs-plugins\64bit") -Force | Out-Null

$ExePath = Join-Path $BuildDir "pie-recorder.exe"
if (-not (Test-Path $ExePath)) {
  $AltExe = Join-Path $BuildDir "Release\pie-recorder.exe"
  if (Test-Path $AltExe) { $ExePath = $AltExe }
}
if (-not (Test-Path $ExePath)) {
  throw "Built executable not found under $BuildDir. Run cmake --build first."
}

Copy-Item $ExePath (Join-Path $StageDir "bin\pie-recorder.exe") -Force
Copy-Item (Join-Path $PSScriptRoot "..\plugin.json") (Join-Path $StageDir "plugin.json") -Force
Copy-Item (Join-Path $PSScriptRoot "..\..\..\LICENSE") (Join-Path $StageDir "LICENSE") -Force

if (Test-Path (Join-Path $ObsSdkDir "bin")) {
  Copy-Item (Join-Path $ObsSdkDir "bin\*") (Join-Path $StageDir "bin\") -Recurse -Force
}
if (Test-Path (Join-Path $ObsSdkDir "data")) {
  Copy-Item (Join-Path $ObsSdkDir "data\*") (Join-Path $StageDir "data\") -Recurse -Force
}
if (Test-Path (Join-Path $ObsSdkDir "obs-plugins\64bit")) {
  Copy-Item (Join-Path $ObsSdkDir "obs-plugins\64bit\*") (Join-Path $StageDir "obs-plugins\64bit\") -Recurse -Force
}

if (Test-Path $ZipPath) { Remove-Item $ZipPath -Force }
Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $ZipPath -CompressionLevel Optimal

$Hash = (Get-FileHash -Path $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
$Size = (Get-Item $ZipPath).Length

Write-Host "[pie-recorder] Packaged : $ZipPath"
Write-Host "[pie-recorder] SizeBytes: $Size"
Write-Host "[pie-recorder] SHA-256  : $Hash"
Write-Host "Update plugins/pie-recorder/plugin.json -> platforms.windows-x64 with these values."
