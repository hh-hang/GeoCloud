param(
    [ValidateSet('720p','1080p')][string]$Resolution = '1080p',
    [ValidateSet(30,60)][int]$FPS = 60,
    [int]$HttpPort = 8080,
    [int]$WsPort = 18081,
    [int]$WsPortB = 0,
    [int]$UdpBase = 41000,
    [int]$WarmSeconds = 300,
    [string]$BindAddress = '127.0.0.1',
    [ValidateSet('auto','h264','h265')][string]$Codec,
    [ValidateSet('auto','nvenc','amf')][string]$VideoBackend,
    [ValidateRange(0,64)][int]$Gpu = 0,
    [string]$Python,
    [string]$ConfigFile = 'geocloud.local.env',
    [string]$BuildDir,
    [string]$ExePath,
    [string]$ContentRoot = '.',
    [string]$CatalogFile,
    [string]$WebRoot,
    [string]$InitialScene,
    [string[]]$AllowedOrigin = @(),
    [string[]]$AllowedAssetOrigin = @(),
    [ValidateRange(1,2)][int]$MaxSessions = 2,
    [string]$InstalledDir,
    [string]$Tileset,
    [string]$FontPath,
    [ValidateSet('globe','terrain','tileset','geojson')][string]$Example,
    [ValidateSet('Shared','Independent')][string]$SceneSharing,
    [switch]$Offline,
    [switch]$LiveTiles,
    [switch]$AutoTravel,
    [switch]$DemandMerge,
    [switch]$PredictPreload,
    [switch]$DesktopPreview
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/local_config.ps1"
Read-GeoCloudConfig $ConfigFile

if (!$PSBoundParameters.ContainsKey('Resolution') -and $env:GEOCLOUD_RESOLUTION) { $Resolution = $env:GEOCLOUD_RESOLUTION }
if (!$PSBoundParameters.ContainsKey('FPS') -and $env:GEOCLOUD_FPS) { $FPS = [int]$env:GEOCLOUD_FPS }
if (!$PSBoundParameters.ContainsKey('HttpPort') -and $env:GEOCLOUD_HTTP_PORT) { $HttpPort = [int]$env:GEOCLOUD_HTTP_PORT }
if (!$PSBoundParameters.ContainsKey('WsPort') -and $env:GEOCLOUD_WS_PORT) { $WsPort = [int]$env:GEOCLOUD_WS_PORT }
if (!$PSBoundParameters.ContainsKey('WsPortB') -and $env:GEOCLOUD_WS_PORT_B) { $WsPortB = [int]$env:GEOCLOUD_WS_PORT_B }
if (!$PSBoundParameters.ContainsKey('UdpBase') -and $env:GEOCLOUD_UDP_BASE) { $UdpBase = [int]$env:GEOCLOUD_UDP_BASE }
if (!$PSBoundParameters.ContainsKey('BindAddress') -and $env:GEOCLOUD_BIND_ADDRESS) { $BindAddress = $env:GEOCLOUD_BIND_ADDRESS }
if (!$PSBoundParameters.ContainsKey('Codec')) {
    if ($env:GEOCLOUD_CODEC) { $Codec = $env:GEOCLOUD_CODEC }
    elseif ($env:GEOCLOUD_WORKER_CODEC) { $Codec = $env:GEOCLOUD_WORKER_CODEC }
    else { $Codec = 'auto' }
}
if (!$PSBoundParameters.ContainsKey('VideoBackend')) {
    if ($env:GEOCLOUD_VIDEO_BACKEND) { $VideoBackend = $env:GEOCLOUD_VIDEO_BACKEND }
    else { $VideoBackend = 'auto' }
}
$env:GEOCLOUD_VIDEO_BACKEND = $VideoBackend.ToLowerInvariant()
if (!$PSBoundParameters.ContainsKey('Gpu') -and $env:GEOCLOUD_GPU) { $Gpu = [int]$env:GEOCLOUD_GPU }
if (!$PSBoundParameters.ContainsKey('MaxSessions') -and $env:GEOCLOUD_MAX_SESSIONS) { $MaxSessions = [int]$env:GEOCLOUD_MAX_SESSIONS }
if (!$PSBoundParameters.ContainsKey('ContentRoot') -and $env:GEOCLOUD_CONTENT_ROOT) { $ContentRoot = $env:GEOCLOUD_CONTENT_ROOT }
if (!$PSBoundParameters.ContainsKey('CatalogFile') -and $env:GEOCLOUD_CATALOG_FILE) { $CatalogFile = $env:GEOCLOUD_CATALOG_FILE }
if (!$PSBoundParameters.ContainsKey('WebRoot') -and $env:GEOCLOUD_WEB_ROOT) { $WebRoot = $env:GEOCLOUD_WEB_ROOT }
if (!$PSBoundParameters.ContainsKey('InitialScene') -and $env:GEOCLOUD_INITIAL_SCENE) { $InitialScene = $env:GEOCLOUD_INITIAL_SCENE }
if (!$PSBoundParameters.ContainsKey('AllowedOrigin') -and $env:GEOCLOUD_ALLOWED_ORIGIN) {
    $AllowedOrigin = @($env:GEOCLOUD_ALLOWED_ORIGIN -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}
if (!$PSBoundParameters.ContainsKey('AllowedAssetOrigin') -and $env:GEOCLOUD_ALLOWED_ASSET_ORIGIN) {
    $AllowedAssetOrigin = @($env:GEOCLOUD_ALLOWED_ASSET_ORIGIN -split ',' | ForEach-Object { $_.Trim() } | Where-Object { $_ })
}

if (!$SceneSharing) {
    $SceneSharing = if ($Tileset) { 'Shared' } else { 'Independent' }
}
if ($CatalogFile -and ($Example -or $Tileset -or $SceneSharing -ne 'Independent')) {
    throw 'CatalogFile uses independent registered scenes. Select the default with InitialScene.'
}
if ($InitialScene -and $Example) { throw 'Choose either InitialScene or Example.' }
if ($SceneSharing -eq 'Independent' -and $Tileset) {
    throw 'Independent scenes use CatalogFile and InitialScene for custom content, or Example for the workbench.'
}
$Python = Get-GeoCloudPython $Python
$build = Get-GeoCloudBuildDir $BuildDir
$content = Resolve-GeoCloudPath $ContentRoot
if (!$ExePath) { $ExePath = Join-Path $build 'Release/geocloud_server.exe' }
$exe = Resolve-GeoCloudPath $ExePath
if (!(Test-Path -LiteralPath $exe -PathType Leaf)) { throw "Executable not found: $exe. Restore the runtime files or build from source with scripts/build.ps1 -Setup." }
if (!$WsPortB) { $WsPortB = $WsPort + 1 }

if ($Offline) {
    $presetKeys = @('GEOCLOUD_CESIUM_ION_ASSET','GEOCLOUD_CESIUM_TILESET','GEOCLOUD_TILESET',
        'GEOCLOUD_DEFAULT_TILESET','GEOCLOUD_FUSE_TILESET','GEOCLOUD_VECTOR','GEOCLOUD_VECTOR_PATH','GEOCLOUD_VECTOR_LAYER_ID','GEOCLOUD_VECTOR_DATASET_ID',
        'GEOCLOUD_CESIUM_ION_TOKEN','GEOCLOUD_CESIUM_ION_IMAGERY','GEOCLOUD_CESIUM_IMAGERY',
        'GEOCLOUD_IMAGERY_TEMPLATE','GEOCLOUD_IMAGERY_CREDIT',
        'GEOCLOUD_TURN_URLS','GEOCLOUD_TURN_SHARED_SECRET')
    foreach ($key in $presetKeys) { [Environment]::SetEnvironmentVariable($key, $null, 'Process') }
    $env:GEOCLOUD_CESIUM_ION_ASSET = '0'
}
$scene = 'globe'
if ($Tileset -and $Tileset -notmatch '^https://' -and ![IO.Path]::IsPathRooted($Tileset)) { $Tileset = Join-Path $content $Tileset }
if (!$FontPath) { $FontPath = $env:GEOCLOUD_FONT }
if ($FontPath) {
    $env:GEOCLOUD_FONT = Resolve-GeoCloudPath $FontPath
    if (!(Test-Path -LiteralPath $env:GEOCLOUD_FONT -PathType Leaf)) { throw "Label font not found: $env:GEOCLOUD_FONT" }
}

if (!$InstalledDir) {
    $cache = Join-Path $build 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cache) {
        $line = Select-String -LiteralPath $cache -Pattern '^VCPKG_INSTALLED_DIR:PATH=(.+)$' | Select-Object -First 1
        if ($line -and (Test-Path -LiteralPath $line.Matches[0].Groups[1].Value -PathType Container)) {
            $InstalledDir = $line.Matches[0].Groups[1].Value
        }
    }
}
if (!$InstalledDir) { $InstalledDir = 'vcpkg_installed' }
$deps = Join-Path (Resolve-GeoCloudPath $InstalledDir) 'x64-windows'
$nativePrefix = $env:CESIUM_NATIVE_ROOT
if (!$nativePrefix) { $nativePrefix = '.local-deps/cesium-native/install' }
$nativeBin = Join-Path (Split-Path -Parent (Resolve-GeoCloudPath $nativePrefix)) 'build/vcpkg_installed/x64-windows/bin'
$dllDirs = @((Split-Path -Parent $exe), (Join-Path $deps 'bin'), $nativeBin) | Where-Object { Test-Path -LiteralPath $_ -PathType Container }
$env:PATH = ($dllDirs -join ';') + ';' + $env:PATH
foreach ($base in @((Join-Path $GeoCloudRoot 'runtime-data'), (Join-Path $deps 'share'))) {
    $proj = Join-Path $base 'proj'
    if (!$env:PROJ_DATA -and (Test-Path -LiteralPath (Join-Path $proj 'proj.db'))) { $env:PROJ_DATA = $proj }
    $gdal = Join-Path $base 'gdal'
    if (!$env:GDAL_DATA -and (Test-Path -LiteralPath $gdal -PathType Container)) { $env:GDAL_DATA = $gdal }
}

if ($Resolution -eq '1080p') { $env:GEOCLOUD_WIDTH = '1920'; $env:GEOCLOUD_HEIGHT = '1080' }
else { $env:GEOCLOUD_WIDTH = '1280'; $env:GEOCLOUD_HEIGHT = '720' }
$env:GEOCLOUD_WORKER_FPS = "$FPS"
$defaultExamples = Join-Path $GeoCloudRoot 'examples'
$hasBundledExamples = (Test-Path -LiteralPath (Join-Path $defaultExamples 'config/scenes.json') -PathType Leaf) -and
                      (Test-Path -LiteralPath (Join-Path $content 'assets/demo/vectors/demo.geojson') -PathType Leaf)
if ($Example -and !$hasBundledExamples) {
    throw 'Bundled examples require the source repository examples/ and assets/demo/ files.'
}
if ($WebRoot) { $WebRoot = Resolve-GeoCloudPath $WebRoot }
elseif ($hasBundledExamples -and !$CatalogFile) { $WebRoot = $defaultExamples }
$clientRoot = Join-Path $GeoCloudRoot 'web'
$launch = @(
    (Join-Path $PSScriptRoot 'geocloud_service.py'),
    '--exe', $exe,
    '--content-root', $content,
    '--work-dir', (Join-Path $build "geocloud_service-$HttpPort-$WsPort"),
    '--scene-mode', $scene, '--max-sessions', $MaxSessions, '--scene-sharing', $SceneSharing.ToLowerInvariant(),
    '--http-port', $HttpPort, '--ws-port', $WsPort, '--ws-port-b', $WsPortB,
    '--udp-base', $UdpBase, '--bind-address', $BindAddress, '--gpu', $Gpu,
    '--codec', $Codec, '--warm-seconds', $WarmSeconds
)
if ((Test-Path -LiteralPath (Join-Path $clientRoot 'dist/geocloud.bundle.js') -PathType Leaf) -or
    (Test-Path -LiteralPath (Join-Path $clientRoot 'dist/index.js') -PathType Leaf)) { $launch += @('--client-root', $clientRoot) }
if ($WebRoot) { $launch += @('--web-root', $WebRoot) }
foreach ($origin in $AllowedOrigin) { $launch += @('--allowed-origin', $origin) }
foreach ($origin in $AllowedAssetOrigin) { $launch += @('--asset-origin', $origin) }
if ($CatalogFile) { $launch += @('--catalog-file', (Resolve-GeoCloudPath $CatalogFile)) }
if ($InitialScene) { $launch += @('--example-id', $InitialScene) }
if ($Example) { $launch += @('--example', $Example.ToLowerInvariant()) }
elseif ($Offline -and $hasBundledExamples -and !$CatalogFile -and !$InitialScene -and !$Tileset -and $scene -eq 'globe') { $launch += @('--example-id', 'globe') }
if ($DesktopPreview) { $launch += '--desktop-preview' }
if ($Tileset) { $launch += @('--tileset', $Tileset) }
if ($LiveTiles) { $launch += '--live-tiles' }
if ($AutoTravel) { $launch += '--auto-travel' }
if ($DemandMerge) { $launch += '--demand-merge' }
if ($PredictPreload) { $launch += '--predict-preload' }
$env:PYTHONUTF8 = '1'
& $Python -B @launch
if ($LASTEXITCODE) { throw "GeoCloud service exited with code $LASTEXITCODE." }
