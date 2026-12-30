# Builds the Windows installer from the given binaries with NSIS. CI and the release build run it, and the
# signing job runs it again with -Sign, so that the installer carries the signed files.
param(
    [Parameter(Mandatory)][string]$Version,
    [Parameter(Mandatory)][string]$Dll,
    [Parameter(Mandatory)][string]$CacheBuilder,
    [Parameter(Mandatory)][string]$Out,
    [switch]$Sign
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$root = Split-Path $PSScriptRoot
$temp = [IO.Path]::GetTempPath()

# NSIS 3.11, pinned by hash, run from its zip without installing.
$nsisZip = Join-Path $temp 'nsis-3.11.zip'
curl.exe -sSfL -o $nsisZip 'https://downloads.sourceforge.net/project/nsis/NSIS%203/3.11/nsis-3.11.zip'
if ((Get-FileHash -Algorithm SHA256 $nsisZip).Hash -ne 'C7D27F780DDB6CFFB4730138CD1591E841F4B7EDB155856901CDF5F214394FA1') {
    throw 'nsis-3.11.zip does not match its pinned SHA-256'
}
Expand-Archive $nsisZip -DestinationPath $temp -Force

# The installer script takes every file from its own folder.
$stage = Join-Path $temp "installer-$([guid]::NewGuid())"
New-Item -ItemType Directory -Path $stage | Out-Null
foreach ($file in 'SC4PlopAndPaintInstaller.nsi', 'SC4PlopAndPaint.ini', 'SC4PlopAndPaint.dat', 'THIRD_PARTY_NOTICES.txt') {
    Copy-Item (Join-Path $root "dist/$file") $stage
}
Copy-Item (Join-Path $root 'LICENSE.txt') $stage
Copy-Item (Join-Path $root 'vendor/sc4-properties/new_properties.xml') (Join-Path $stage 'PropertyMapper.xml')
Copy-Item $Dll (Join-Path $stage 'SC4PlopAndPaint.dll')
Copy-Item $CacheBuilder (Join-Path $stage '_SC4PlopAndPaintCacheBuilder.exe')

$minPath = Join-Path $root 'dist/MIN_SC4_RENDER_SERVICES.txt'
$min = (Get-Content -Path $minPath -Raw).Trim()
if ($min -notmatch '^v?(\d+)\.(\d+)\.(\d+)$') {
    throw "Invalid SC4 Render Services minimum version in ${minPath}: '$min'"
}
$defines = @(
    "/DAPP_VERSION=$Version"
    "/DMIN_RENDER_SERVICES_VERSION_MAJOR=$($Matches[1])"
    "/DMIN_RENDER_SERVICES_VERSION_MINOR=$($Matches[2])"
    "/DMIN_RENDER_SERVICES_VERSION_BUILD=$($Matches[3])"
)
if ($Sign) { $defines += '/DSIGN' }
& (Join-Path $temp 'nsis-3.11/makensis.exe') @defines (Join-Path $stage 'SC4PlopAndPaintInstaller.nsi')
Copy-Item (Join-Path $stage "SC4PlopAndPaint-$Version-Setup.exe") $Out -Force
