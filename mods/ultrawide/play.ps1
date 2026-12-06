param(
    [switch]$Intro,
    [switch]$Check,
    [switch]$SeriesS,
    [ValidateSet('21:9', '32:9')][string]$AspectRatio = '21:9'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $root 'bin'
$ini = Join-Path $root 'options.ini'
. (Join-Path $bin 'options.ps1')
$options = Read-Options $ini
if (-not $options['game_dir']) { throw 'Set the game directory with configure.cmd first.' }

$required = @(
    (Join-Path $bin 'larp.exe')
    (Join-Path $bin 'dxgi.dll')
    (Join-Path $options['game_dir'] 'game_scarlett_master.exe')
)
foreach ($file in $required) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Required file is missing: $file" }
}

$profileName = if ($SeriesS) { 'Series S' } else { 'Series X' }
Write-Host "CNF ultrawide ($profileName, $AspectRatio), base resolution: $($options['resolution'])."
if ($Check) {
    Write-Host 'Required files found. Code signatures are checked when the game image loads.'
    return
}

$env:CNF_ULTRAWIDE = '1'
$env:CNF_ULTRAWIDE_BASE_RESOLUTION = $options['resolution']
$env:CNF_ULTRAWIDE_ASPECT_RATIO = $AspectRatio
& (Join-Path $bin 'launch.ps1') -Intro:$Intro -SeriesS:$SeriesS
exit $LASTEXITCODE
