# Exercise build orchestration without downloading dependencies or invoking a compiler.
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$tempBase = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$fixtureRoot = Join-Path $tempBase ('GeoCloud-build-check-' + [guid]::NewGuid().ToString('N'))
$previousCmake = Get-Item Function:\cmake -ErrorAction SilentlyContinue

function Assert-That([bool]$Condition, [string]$Message) {
    if (!$Condition) { throw $Message }
}
function Assert-Fails([scriptblock]$Action, [string]$Message) {
    $failed = $false
    try { & $Action } catch { $failed = $true }
    Assert-That $failed $Message
}
function Reset-Captures {
    $global:GeoCloudBuildCalls.Clear()
    $global:GeoCloudBuildSteps.Clear()
    $global:GeoCloudBuildFailure = ''
    $global:LASTEXITCODE = 0
}

try {
    $scripts = Join-Path $fixtureRoot 'scripts'
    $sdk = Join-Path $fixtureRoot 'Video Codec SDK'
    $amf = Join-Path $fixtureRoot 'amf headers'
    $vcpkg = Join-Path $fixtureRoot 'vcpkg tools'
    New-Item -ItemType Directory -Path $scripts, (Join-Path $sdk 'Interface'), (Join-Path $amf 'amf/public/include/core'), (Join-Path $vcpkg 'scripts/buildsystems') -Force | Out-Null
    Copy-Item -LiteralPath (Join-Path $repoRoot 'scripts/build.ps1'), (Join-Path $repoRoot 'scripts/local_config.ps1') -Destination $scripts
    Set-Content -LiteralPath (Join-Path $sdk 'Interface/nvEncodeAPI.h') -Value ''
    Set-Content -LiteralPath (Join-Path $amf 'amf/public/include/core/VulkanAMF.h') -Value ''
    Set-Content -LiteralPath (Join-Path $vcpkg 'scripts/buildsystems/vcpkg.cmake') -Value ''
    @(
        'param([string]$VcpkgRoot, [string]$AmfRoot, [switch]$WithoutAmf)'
        '$global:GeoCloudBuildSteps.Add("dependencies")'
        'if ($global:GeoCloudBuildFailure -eq "dependencies") { throw "Dependency preparation failed." }'
    ) | Set-Content -LiteralPath (Join-Path $scripts 'install_deps.ps1')
    @(
        'param([string]$VcpkgRoot, [string]$Generator)'
        '$global:GeoCloudBuildSteps.Add("cesium")'
    ) | Set-Content -LiteralPath (Join-Path $scripts 'build_cesium_native.ps1')

    $global:GeoCloudBuildCalls = [Collections.Generic.List[object]]::new()
    $global:GeoCloudBuildSteps = [Collections.Generic.List[string]]::new()
    function global:cmake {
        $global:GeoCloudBuildCalls.Add([string[]]$args)
        $step = if ($args[0] -eq '--build') { 'build' } else { 'configure' }
        $global:GeoCloudBuildSteps.Add($step)
        $global:LASTEXITCODE = if ($global:GeoCloudBuildFailure -eq $step) { 17 } else { 0 }
    }
    $entry = Join-Path $scripts 'build.ps1'
    $common = @{ SdkRoot=$sdk; VcpkgRoot=$vcpkg; Generator='Fixture Generator'; BuildDir=(Join-Path $fixtureRoot 'build output') }

    Reset-Captures
    & $entry @common -Target @('geocloud_server', 'geocloud_cpp_sdk_test') -CudaArchitectures '86-real;89-virtual'
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'configure,build') 'Default build must configure before compiling.'
    $configure = $global:GeoCloudBuildCalls[0]
    Assert-That ($configure -contains "-DNVENC_SDK_ROOT=$sdk") 'SDK path with spaces was split.'
    Assert-That ($configure -contains ("-DCMAKE_TOOLCHAIN_FILE=" + (Join-Path $vcpkg 'scripts/buildsystems/vcpkg.cmake'))) 'Toolchain path with spaces was split.'
    Assert-That ($configure -contains '-DCMAKE_CUDA_ARCHITECTURES=86-real;89-virtual') 'CUDA architecture list was split.'
    Assert-That (($global:GeoCloudBuildCalls[1] -join '|').EndsWith('--target|geocloud_server|geocloud_cpp_sdk_test')) 'Build targets were not forwarded.'
    Write-Output 'PASS configure/build order and argument forwarding.'

    Reset-Captures
    & $entry @common -ConfigureOnly -WithoutCesium -UseInstalledDependencies
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'configure') 'ConfigureOnly must not compile.'
    Assert-That ($global:GeoCloudBuildCalls[0] -contains '-DGEOCLOUD_ENABLE_CESIUM=OFF') 'Model-only configuration was lost.'
    Assert-That ($global:GeoCloudBuildCalls[0] -contains '-DVCPKG_MANIFEST_INSTALL=OFF') 'Installed-dependency reuse was lost.'
    Write-Output 'PASS configuration-only mode and optional dependencies.'

    Reset-Captures
    & $entry -ConfigureOnly -WithoutCuda -AmfRoot $amf -VcpkgRoot $vcpkg -Generator 'Fixture Generator' -BuildDir $common.BuildDir
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'configure') 'WithoutCuda ConfigureOnly must configure.'
    Assert-That ($global:GeoCloudBuildCalls[0] -contains '-DGEOCLOUD_ENABLE_CUDA=OFF') 'WithoutCuda flag was not forwarded.'
    Assert-That ($global:GeoCloudBuildCalls[0] -contains "-DGEOCLOUD_AMF_ROOT=$amf") 'AMF root path with spaces was not forwarded.'
    Assert-That (!($global:GeoCloudBuildCalls[0] | Where-Object { $_ -like '-DNVENC_SDK_ROOT=*' })) 'WithoutCuda must not pass NVENC_SDK_ROOT.'
    Write-Output 'PASS AMD/AMF build configuration without CUDA or NVENC SDK.'

    Reset-Captures
    Assert-Fails { & $entry -ConfigureOnly -SdkRoot (Join-Path $fixtureRoot 'missing-sdk') -VcpkgRoot $vcpkg -Generator 'Fixture Generator' -BuildDir $common.BuildDir } 'Explicit invalid SdkRoot should fail.'
    Write-Output 'PASS explicit missing SdkRoot fails fast.'

    Reset-Captures
    Assert-Fails { & $entry -ConfigureOnly -WithoutCuda -WithoutAmf -VcpkgRoot $vcpkg -Generator 'Fixture Generator' -BuildDir $common.BuildDir } 'Disabling both CUDA and AMF should fail.'
    Write-Output 'PASS disabling both video backends fails fast.'

    Reset-Captures
    & $entry -BuildOnly -BuildDir $common.BuildDir
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'build') 'BuildOnly must not configure or prepare dependencies.'
    Assert-That (!($global:GeoCloudBuildCalls[0] -contains '--target')) 'BuildOnly must preserve default CMake targets.'
    Write-Output 'PASS incremental build without SDK checks.'

    Reset-Captures
    & $entry @common -Setup
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'dependencies,cesium,configure,build') 'Setup workflow order changed.'
    Assert-That (($global:GeoCloudBuildCalls[1] -join '|').EndsWith('--target|geocloud_server')) 'Setup default must build the server.'
    Write-Output 'PASS first-time setup and server target.'

    Reset-Captures
    & $entry @common -Setup -WithoutCesium -Target geocloud_cpp_sdk_test
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'dependencies,configure,build') 'Model-only setup must skip Cesium compilation.'
    Assert-That (($global:GeoCloudBuildCalls[1] -join '|').EndsWith('--target|geocloud_cpp_sdk_test')) 'Setup must accept an explicit target.'
    Write-Output 'PASS setup without Cesium and explicit target.'

    Reset-Captures
    Assert-Fails { & $entry @common -Setup -BuildOnly } 'Conflicting modes were accepted.'
    Assert-That ($global:GeoCloudBuildSteps.Count -eq 0) 'Invalid modes started a workflow.'
    Write-Output 'PASS conflicting modes stop before side effects.'

    Reset-Captures
    $global:GeoCloudBuildFailure = 'dependencies'
    Assert-Fails { & $entry @common -Setup } 'Dependency failure was ignored.'
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'dependencies') 'Failed setup continued to configure.'
    Write-Output 'PASS dependency failure stops setup.'

    Reset-Captures
    $global:GeoCloudBuildFailure = 'configure'
    Assert-Fails { & $entry @common } 'Configuration failure was ignored.'
    Assert-That (($global:GeoCloudBuildSteps -join ',') -eq 'configure') 'Compilation started after failed configuration.'
    Write-Output 'PASS configuration failure stops compilation.'

    Reset-Captures
    $global:GeoCloudBuildFailure = 'build'
    Assert-Fails { & $entry -BuildOnly } 'Compiler failure was ignored.'
    Write-Output 'PASS compiler failure is reported.'
} finally {
    if ($previousCmake) {
        Set-Item Function:\global:cmake -Value $previousCmake.ScriptBlock
    } else {
        Remove-Item Function:\cmake -ErrorAction SilentlyContinue
    }
    Remove-Variable GeoCloudBuildCalls,GeoCloudBuildSteps,GeoCloudBuildFailure -Scope Global -ErrorAction SilentlyContinue
    $global:LASTEXITCODE = 0
    $resolved = [IO.Path]::GetFullPath($fixtureRoot)
    if (!$resolved.StartsWith($tempBase, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($resolved) -notlike 'GeoCloud-build-check-*') {
        throw 'Temporary test path escaped its intended directory.'
    }
    if (Test-Path -LiteralPath $resolved) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
