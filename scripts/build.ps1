<#
.SYNOPSIS
Prepare, configure and build GeoCloud.
.EXAMPLE
.\scripts\build.ps1 -Setup -SdkRoot 'C:\SDK\Video_Codec_SDK'
.EXAMPLE
.\scripts\build.ps1 -Setup -WithoutCuda
.EXAMPLE
.\scripts\build.ps1 -ConfigureOnly -CudaArchitectures '89'
.EXAMPLE
.\scripts\build.ps1 -BuildOnly -Target geocloud_server
#>
[CmdletBinding(DefaultParameterSetName = 'Build')]
param(
    [Parameter(ParameterSetName = 'Setup')][switch]$Setup,
    [Parameter(ParameterSetName = 'Configure')][switch]$ConfigureOnly,
    [Parameter(ParameterSetName = 'Compile')][switch]$BuildOnly,
    [string]$SdkRoot,
    [string]$AmfRoot,
    [string]$VcpkgRoot,
    [string]$BuildDir,
    [string]$CudaArchitectures,
    [string]$Generator,
    [string]$CesiumRoot,
    [string]$InstalledDir = 'vcpkg_installed',
    [switch]$UseInstalledDependencies,
    [switch]$WithoutCesium,
    [switch]$WithoutCuda,
    [switch]$WithoutAmf,
    [string[]]$Target
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/local_config.ps1"

if (!$BuildOnly) {
    Read-GeoCloudConfig
    if ($Setup) {
        $depArgs = @{ VcpkgRoot = $VcpkgRoot }
        if ($AmfRoot) { $depArgs['AmfRoot'] = $AmfRoot }
        if ($WithoutAmf) { $depArgs['WithoutAmf'] = $true }
        & "$PSScriptRoot/install_deps.ps1" @depArgs
        if (!$WithoutCesium) {
            & "$PSScriptRoot/build_cesium_native.ps1" -VcpkgRoot $VcpkgRoot -Generator $Generator
        }
    }
    $VcpkgRoot = Get-GeoCloudVcpkgRoot $VcpkgRoot
    $toolchain = Join-Path $VcpkgRoot 'scripts/buildsystems/vcpkg.cmake'
    if (!(Test-Path -LiteralPath $toolchain)) {
        throw 'Run scripts/build.ps1 -Setup first or pass -VcpkgRoot.'
    }
    $Generator = Get-GeoCloudGenerator $Generator
    $options = @("-DCMAKE_TOOLCHAIN_FILE=$toolchain",
        '-DVCPKG_TARGET_TRIPLET=x64-windows', "-DVCPKG_INSTALLED_DIR=$(Resolve-GeoCloudPath $InstalledDir)",
        '-DVCPKG_MANIFEST_MODE=ON')
    $hasCudaEnabled = $false
    if ($WithoutCuda) {
        $options += '-DGEOCLOUD_ENABLE_CUDA=OFF'
    } else {
        $explicitSdk = $PSBoundParameters.ContainsKey('SdkRoot') -and [bool]$SdkRoot
        if (!$SdkRoot) { $SdkRoot = $env:NVENC_SDK_ROOT }
        if (!$SdkRoot) { $SdkRoot = '.local-deps/Video_Codec_SDK' }
        $resolvedSdk = Resolve-GeoCloudPath $SdkRoot
        $hasNvencHeaders = (Test-Path -LiteralPath (Join-Path $resolvedSdk 'Interface/nvEncodeAPI.h')) -or
                           (Test-Path -LiteralPath (Join-Path $resolvedSdk 'include/nvEncodeAPI.h'))
        if ($hasNvencHeaders) {
            $options = @("-DNVENC_SDK_ROOT=$resolvedSdk") + $options
            if ($CudaArchitectures) { $options += "-DCMAKE_CUDA_ARCHITECTURES=$CudaArchitectures" }
            $hasCudaEnabled = $true
        } elseif ($explicitSdk) {
            throw "NVENC headers not found under $resolvedSdk. Pass -SdkRoot or set NVENC_SDK_ROOT to the NVIDIA Video Codec SDK, or pass -WithoutCuda for AMD AMF builds."
        } else {
            Write-Host "[INFO] NVENC headers not found under $resolvedSdk; disabling CUDA/NVENC backend (pass -SdkRoot to enable NVIDIA CUDA/NVENC)."
            $options += '-DGEOCLOUD_ENABLE_CUDA=OFF'
        }
    }
    $hasAmfEnabled = $false
    if ($WithoutAmf) {
        $options += '-DGEOCLOUD_ENABLE_AMF=OFF'
    } else {
        $explicitAmf = $PSBoundParameters.ContainsKey('AmfRoot') -and [bool]$AmfRoot
        $resolvedAmf = Get-GeoCloudAmfRoot $AmfRoot
        $hasAmfHeaders = (Test-Path -LiteralPath (Join-Path $resolvedAmf 'amf/public/include/core/VulkanAMF.h')) -or
                         (Test-Path -LiteralPath (Join-Path $resolvedAmf 'include/core/VulkanAMF.h')) -or
                         (Test-Path -LiteralPath (Join-Path $resolvedAmf 'core/VulkanAMF.h'))
        if ($hasAmfHeaders) {
            $options += "-DGEOCLOUD_AMF_ROOT=$resolvedAmf"
            $hasAmfEnabled = $true
        } elseif ($explicitAmf) {
            throw "AMD AMF headers not found under $resolvedAmf. Run scripts/install_deps.ps1 or pass a valid -AmfRoot."
        } else {
            $options += '-DGEOCLOUD_ENABLE_AMF=OFF'
        }
    }
    if (!$hasCudaEnabled -and !$hasAmfEnabled) {
        throw 'No video encoding backend available. Run scripts/install_deps.ps1 (for .local-deps/amf) or pass -SdkRoot for NVIDIA Video Codec SDK.'
    }
    $options += if ($UseInstalledDependencies) { '-DVCPKG_MANIFEST_INSTALL=OFF' } else { '-DVCPKG_MANIFEST_INSTALL=ON' }
    if ($WithoutCesium) {
        $options += '-DGEOCLOUD_ENABLE_CESIUM=OFF'
    } else {
        if (!$CesiumRoot) { $CesiumRoot = $env:CESIUM_NATIVE_ROOT }
        if (!$CesiumRoot) { $CesiumRoot = '.local-deps/cesium-native/install' }
        $options += @('-DGEOCLOUD_ENABLE_CESIUM=ON', "-DGEOCLOUD_CESIUM_NATIVE_ROOT=$(Resolve-GeoCloudPath $CesiumRoot)")
    }
    & cmake -S $GeoCloudRoot -B (Get-GeoCloudBuildDir $BuildDir) -G $Generator -A x64 @options
    if ($LASTEXITCODE) { throw 'CMake configuration failed. If the toolchain or project location changed, use a new -BuildDir.' }
}

if (!$ConfigureOnly) {
    # First-time setup builds the server; other builds keep CMake's default targets unless specified.
    if ($Setup -and !$PSBoundParameters.ContainsKey('Target')) { $Target = @('geocloud_server') }
    $options = @()
    if ($Target) { $options = @('--target') + $Target }
    & cmake --build (Get-GeoCloudBuildDir $BuildDir) --config Release --parallel @options
    if ($LASTEXITCODE) { throw 'Build failed.' }
}
