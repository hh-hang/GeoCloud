param(
    [string]$VcpkgRoot,
    [string]$AmfRoot,
    [switch]$WithoutAmf
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/local_config.ps1"
Read-GeoCloudConfig
if (!$WithoutAmf) {
    $AmfRoot = Get-GeoCloudAmfRoot $AmfRoot
    Initialize-GeoCloudSparseCheckout $AmfRoot 'https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git' '57ee0cfb0e1a08d9041f77435653794c1b012be0' 'amf/public/include' 'amf/public/include/core/VulkanAMF.h'
}
$VcpkgRoot = Get-GeoCloudVcpkgRoot $VcpkgRoot
$baseline = (Get-Content -LiteralPath (Join-Path $GeoCloudRoot 'vcpkg.json') -Raw | ConvertFrom-Json).'builtin-baseline'
Initialize-GeoCloudCheckout $VcpkgRoot 'https://github.com/microsoft/vcpkg.git' $baseline 'scripts/buildsystems/vcpkg.cmake'
$vcpkg = Join-Path $VcpkgRoot 'vcpkg.exe'
if (!(Test-Path -LiteralPath $vcpkg)) {
    & (Join-Path $VcpkgRoot 'bootstrap-vcpkg.bat') -disableMetrics
    if ($LASTEXITCODE) { throw 'vcpkg bootstrap failed' }
}
& $vcpkg install --triplet x64-windows "--x-manifest-root=$GeoCloudRoot" "--x-install-root=$GeoCloudRoot/vcpkg_installed"
if ($LASTEXITCODE) { throw 'vcpkg dependency installation failed' }
