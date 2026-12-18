# Shared setup for build and runtime entry points.
$GeoCloudRoot = Split-Path -Parent $PSScriptRoot

function Resolve-GeoCloudPath([string]$Path) {
    if (-not [IO.Path]::IsPathRooted($Path)) { $Path = Join-Path $GeoCloudRoot $Path }
    return [IO.Path]::GetFullPath($Path)
}

function Read-GeoCloudConfig([string]$ConfigFile = 'geocloud.local.env') {
    if (-not $ConfigFile) { return }
    $path = Resolve-GeoCloudPath $ConfigFile
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
        if ($ConfigFile -eq 'geocloud.local.env') { return }
        throw "Configuration file not found: $path"
    }
    foreach ($line in (Get-Content -LiteralPath $path -Encoding UTF8)) {
        if ($line -notmatch '^\s*([A-Za-z_][A-Za-z_0-9]*)\s*=(.*)$') { continue }
        $key = $Matches[1]
        $value = $Matches[2].Trim()
        if ($value.Length -ge 2 -and $value[0] -in '"', "'" -and $value[0] -eq $value[$value.Length - 1]) {
            $value = $value.Substring(1, $value.Length - 2)
        }
        if ($value -and $null -eq [Environment]::GetEnvironmentVariable($key, 'Process')) {
            [Environment]::SetEnvironmentVariable($key, $value, 'Process')
        }
    }
}

function Get-GeoCloudVcpkgRoot([string]$Root) {
    if (-not $Root) { $Root = $env:VCPKG_ROOT }
    if (-not $Root) { $Root = '.local-deps/vcpkg' }
    return Resolve-GeoCloudPath $Root
}

function Get-GeoCloudBuildDir([string]$BuildDir) {
    if ($BuildDir) { return Resolve-GeoCloudPath $BuildDir }
    return Join-Path $GeoCloudRoot 'build'
}

function Get-GeoCloudAmfRoot([string]$Root) {
    if (-not $Root) { $Root = $env:AMF_ROOT }
    if (-not $Root) { $Root = '.local-deps/amf' }
    return Resolve-GeoCloudPath $Root
}

function Initialize-GeoCloudSparseCheckout([string]$Path, [string]$Url, [string]$Revision, [string]$SparsePath, [string]$Marker) {
    if (Test-Path -LiteralPath (Join-Path $Path $Marker)) { return }
    if (!(Test-Path -LiteralPath (Join-Path $Path '.git'))) {
        if (Test-Path -LiteralPath $Path) { throw "Not a dependency checkout: $Path" }
        New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force | Out-Null
        & git init $Path
        if ($LASTEXITCODE) { throw "git init failed: $Path" }
    }
    $origin = & git -C $Path config --get remote.origin.url
    if ($LASTEXITCODE) {
        & git -C $Path remote add origin $Url
        if ($LASTEXITCODE) { throw "Configuring origin failed: $Path" }
    } elseif ($origin -ne $Url) {
        throw "Unexpected dependency origin: $Path"
    }
    & git -C $Path sparse-checkout set --cone $SparsePath
    if ($LASTEXITCODE) { throw "Configuring sparse-checkout failed: $Path" }
    & git -C $Path fetch --depth 1 --filter=blob:none origin $Revision
    if ($LASTEXITCODE) { throw "Fetching pinned revision failed: $Revision" }
    & git -C $Path checkout --detach FETCH_HEAD
    if ($LASTEXITCODE) { throw "Checking out pinned revision failed: $Revision" }
}

function Initialize-GeoCloudCheckout([string]$Path, [string]$Url, [string]$Revision, [string]$Marker) {
    if (Test-Path -LiteralPath (Join-Path $Path $Marker)) { return }
    if (!(Test-Path -LiteralPath (Join-Path $Path '.git'))) {
        if (Test-Path -LiteralPath $Path) { throw "Not a dependency checkout: $Path" }
        New-Item -ItemType Directory -Path (Split-Path -Parent $Path) -Force | Out-Null
        & git init $Path
        if ($LASTEXITCODE) { throw "git init failed: $Path" }
    }
    $origin = & git -C $Path config --get remote.origin.url
    if ($LASTEXITCODE) {
        & git -C $Path remote add origin $Url
        if ($LASTEXITCODE) { throw "Configuring origin failed: $Path" }
    } elseif ($origin -ne $Url) {
        throw "Unexpected dependency origin: $Path"
    }
    & git -C $Path fetch --depth 1 origin $Revision
    if ($LASTEXITCODE) { throw "Fetching pinned revision failed: $Revision" }
    & git -C $Path checkout --detach FETCH_HEAD
    if ($LASTEXITCODE) { throw "Checking out pinned revision failed: $Revision" }
}

function Get-GeoCloudGenerator([string]$Generator) {
    if ($Generator) { return $Generator }
    $vswhere = Join-Path "${env:ProgramFiles(x86)}" 'Microsoft Visual Studio/Installer/vswhere.exe'
    if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio with the Desktop development with C++ workload.' }
    $version = & $vswhere -latest -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property catalog_productLineVersion | Select-Object -First 1
    switch ($version) {
        { $_ -in '2022', '17' } { return 'Visual Studio 17 2022' }
        { $_ -in '2026', '18' } { return 'Visual Studio 18 2026' }
        default { throw "Unsupported Visual Studio version: '$version'. Pass -Generator to select an installed toolchain." }
    }
}

function Get-GeoCloudPython([string]$Python) {
    if ($Python) { return (Get-Command $Python -CommandType Application -ErrorAction Stop).Source }
    $launcher = Get-Command py -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($launcher) {
        $exe = & $launcher.Source -3 -c 'import sys; print(sys.executable)' 2>$null
        if ($LASTEXITCODE -eq 0 -and $exe) { return $exe }
    }
    foreach ($name in @('python', 'python3')) {
        $command = Get-Command $name -CommandType Application -ErrorAction SilentlyContinue
        if ($command -and $command.Source -notmatch '[\\/]WindowsApps[\\/]') { return $command.Source }
    }
    throw 'Python 3 was not found. Install Python or pass -Python with its executable path.'
}
