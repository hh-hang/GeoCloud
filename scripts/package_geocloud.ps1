param([string]$BuildDir, [Parameter(Mandatory)][string]$Output)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/local_config.ps1"
$build = Get-GeoCloudBuildDir $BuildDir
$destination = Resolve-GeoCloudPath $Output
if (Test-Path -LiteralPath $destination) { throw "Choose a new output directory: $destination" }
$cache = @{}
foreach ($line in (Get-Content -LiteralPath (Join-Path $build 'CMakeCache.txt'))) {
    if ($line -match '^([^#/:][^:]*):[^=]+=(.*)$') { $cache[$Matches[1]] = $Matches[2] }
}
$hasCuda = $cache['GEOCLOUD_HAS_CUDA_CACHE'] -in @('ON', 'TRUE', '1')
if (!$cache.ContainsKey('GEOCLOUD_HAS_CUDA_CACHE')) { $hasCuda = [bool]$cache['CMAKE_CUDA_ARCHITECTURES'] }
$hasAmf = $cache['GEOCLOUD_HAS_AMF_CACHE'] -in @('ON', 'TRUE', '1')
$architecture = $cache['CMAKE_CUDA_ARCHITECTURES']
if ($hasCuda -and (!$architecture -or $architecture -match '(^|;)native($|;)')) {
    throw 'Configure with explicit -CudaArchitectures for the intended deployment GPUs before packaging.'
}
$exe = Join-Path $build 'Release/geocloud_server.exe'
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Build Release first: $exe" }
$dumpbin = Join-Path (Split-Path -Parent $cache['CMAKE_LINKER']) 'dumpbin.exe'
$triplet = $cache['VCPKG_TARGET_TRIPLET']
$installed = Join-Path $cache['VCPKG_INSTALLED_DIR'] $triplet
$searchDirs = @((Join-Path $installed 'bin'))
if ($cache['CUDA_bin2c_EXECUTABLE']) {
    $searchDirs += Split-Path -Parent $cache['CUDA_bin2c_EXECUTABLE']
}
if ($cache['GEOCLOUD_CESIUM_NATIVE_ROOT']) {
    $native = Split-Path -Parent $cache['GEOCLOUD_CESIUM_NATIVE_ROOT']
    $searchDirs += Join-Path $native "build/vcpkg_installed/$triplet/bin"
}
$bin = Join-Path $destination 'build/Release'
& cmake "-DDUMPBIN=$dumpbin" "-DEXECUTABLE=$exe" "-DSEARCH_DIRS=$($searchDirs -join ';')" "-DOUTPUT=$bin" -P "$PSScriptRoot/collect_runtime.cmake"
if ($LASTEXITCODE) { throw 'Packaging failed dependency verification.' }
New-Item -ItemType Directory -Path (Join-Path $destination 'scripts'), (Join-Path $destination 'runtime-data') -Force | Out-Null
foreach ($name in @('local_config.ps1','run_geocloud.ps1','geocloud_service.py','geocloud_api.py','geocloud_turn.py','geocloud_assets.py','geocloud_catalog.py','geocloud_runtime.py')) {
    Copy-Item -LiteralPath (Join-Path $GeoCloudRoot "scripts/$name") -Destination (Join-Path $destination 'scripts')
}
foreach ($name in @('proj','gdal')) {
    $data = Join-Path $installed "share/$name"
    if (Test-Path -LiteralPath $data) { Copy-Item -LiteralPath $data -Destination (Join-Path $destination 'runtime-data') -Recurse }
}
Copy-Item -LiteralPath (Join-Path $GeoCloudRoot 'geocloud.local.env.example') -Destination $destination
$noticeRoots = @((Join-Path $installed 'share'))
if ($native) { $noticeRoots += Join-Path $native "build/vcpkg_installed/$triplet/share" }
foreach ($noticeRoot in $noticeRoots) {
    foreach ($port in (Get-ChildItem -LiteralPath $noticeRoot -Directory -ErrorAction SilentlyContinue)) {
        $copyright = Join-Path $port.FullName 'copyright'
        if (Test-Path -LiteralPath $copyright -PathType Leaf) {
            $notice = Join-Path $destination "licenses/$($port.Name)"
            New-Item -ItemType Directory -Force -Path $notice | Out-Null
            $filename = if ($noticeRoot -eq $noticeRoots[0]) { 'copyright' } else { 'cesium-dependency-copyright' }
            Copy-Item -LiteralPath $copyright -Destination (Join-Path $notice $filename)
        }
    }
}
if ($native -and (Test-Path -LiteralPath (Join-Path $native 'LICENSE'))) {
    Copy-Item -LiteralPath (Join-Path $native 'LICENSE') -Destination (Join-Path $destination 'licenses/cesium-native.txt')
}
if ($hasAmf -and $cache['GEOCLOUD_AMF_ROOT']) {
    $amfLicense = Join-Path $cache['GEOCLOUD_AMF_ROOT'] 'LICENSE.txt'
    if (Test-Path -LiteralPath $amfLicense -PathType Leaf) {
        Copy-Item -LiteralPath $amfLicense -Destination (Join-Path $destination 'licenses/amf.txt')
    }
}
$projectNotices = Join-Path $GeoCloudRoot 'licenses'
if (Test-Path -LiteralPath $projectNotices -PathType Container) {
    $noticeDestination = Join-Path $destination 'licenses'
    New-Item -ItemType Directory -Force -Path $noticeDestination | Out-Null
    Get-ChildItem -LiteralPath $projectNotices -File | Copy-Item -Destination $noticeDestination
}
$backendSummary = if ($hasCuda -and $hasAmf) { "NVENC + AMF, CUDA architectures: $architecture" }
                  elseif ($hasCuda) { "NVENC-only, CUDA architectures: $architecture" }
                  else { 'AMF-only (no CUDA)' }
Write-Host "Package ready: $destination ($backendSummary)"
Write-Host "Start offline: .\scripts\run_geocloud.ps1 -Offline"
