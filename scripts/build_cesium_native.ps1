param([string]$VcpkgRoot, [string]$Generator)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/local_config.ps1"
Read-GeoCloudConfig
$VcpkgRoot = Get-GeoCloudVcpkgRoot $VcpkgRoot
$toolchain = Join-Path $VcpkgRoot 'scripts/buildsystems/vcpkg.cmake'
if (!(Test-Path -LiteralPath $toolchain)) { throw 'Run scripts/install_deps.ps1 first or pass -VcpkgRoot.' }

$revision = 'fb400852cd8bfb93f9a453a155bda1f5fc8e46e5'
$source = Join-Path $GeoCloudRoot '.local-deps/cesium-native'
Initialize-GeoCloudCheckout $source 'https://github.com/CesiumGS/cesium-native.git' $revision 'CMakeLists.txt'
$head = & git -C $source rev-parse HEAD
if ($LASTEXITCODE -or $head -ne $revision) { throw "Cesium Native must be at $revision. Preserve or move your existing checkout before replacing it." }

$Generator = Get-GeoCloudGenerator $Generator
$build = Join-Path $source 'build'
$prefix = Join-Path $source 'install'
& cmake -S $source -B $build -G $Generator -A x64 "-DCMAKE_TOOLCHAIN_FILE=$toolchain" '-DVCPKG_TARGET_TRIPLET=x64-windows' "-DCMAKE_INSTALL_PREFIX=$prefix" '-DCESIUM_TESTS_ENABLED=OFF'
if ($LASTEXITCODE) { throw 'Cesium Native configuration failed' }
& cmake --build $build --config Release --parallel
if ($LASTEXITCODE) { throw 'Cesium Native build failed' }
& cmake --install $build --config Release
if ($LASTEXITCODE) { throw 'Cesium Native installation failed' }
Write-Host "Cesium Native installed to $prefix."
