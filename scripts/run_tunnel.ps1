param(
    [string]$Url = 'http://127.0.0.1:8082',
    [string]$ConfigFile = 'geocloud.local.env'
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/local_config.ps1"
Read-GeoCloudConfig $ConfigFile

if (-not $env:TUNNEL_TOKEN) {
    throw "Missing TUNNEL_TOKEN. Set TUNNEL_TOKEN=... in $ConfigFile or as an environment variable."
}
$cmd = Get-Command cloudflared -ErrorAction SilentlyContinue
if (-not $cmd) {
    throw 'cloudflared not found in PATH. Install it first (for example: scoop install cloudflared).'
}

& $cmd.Source tunnel run --url $Url
exit $LASTEXITCODE
