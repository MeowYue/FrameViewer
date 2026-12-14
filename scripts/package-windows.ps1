# Run with an x64 Native Tools PowerShell after the Release build.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$QtRoot,
    [string]$Build = (Join-Path $PSScriptRoot "../build-win"),
    [string]$Out = (Join-Path $PSScriptRoot "../dist/FrameViewer-win64")
)
$ErrorActionPreference = "Stop"
$buildPath = (Resolve-Path $Build).Path
$release = Join-Path $buildPath "Release"
$exe = Join-Path $release "FrameViewer.exe"
if (!(Test-Path $exe -PathType Leaf)) { throw "Missing Release binary: $exe" }
$qt = (Resolve-Path $QtRoot).Path
$deployer = Join-Path $qt "bin/windeployqt.exe"
if (!(Test-Path $deployer -PathType Leaf)) { throw "Missing Qt deploy tool: $deployer" }

# vcpkg's app-local deployment copies linked DLLs next to the executable.
$runtimeDlls = @(Get-ChildItem -Path $release -Filter "*.dll" -File)
if (!($runtimeDlls | Where-Object { $_.Name -match '^avcodec.*\.dll$' })) {
    throw "vcpkg app-local FFmpeg DLLs are missing from $release"
}

$destination = [System.IO.Path]::GetFullPath($Out)
$parent = Split-Path -Parent $destination
$null = New-Item -Path $parent -ItemType Directory -Force
$stage = Join-Path $parent (".frameviewer-" + [guid]::NewGuid().ToString("N"))
$null = New-Item -Path $stage -ItemType Directory
try {
    Copy-Item -LiteralPath $exe -Destination $stage
    Copy-Item -LiteralPath (Join-Path $release "FrameViewerUpdater.exe") -Destination $stage
    $runtimeDlls | Copy-Item -Destination $stage
    & $deployer --release --no-translations (Join-Path $stage "FrameViewer.exe")
    if ($LASTEXITCODE -ne 0) { throw "windeployqt failed with exit code $LASTEXITCODE" }
    $tls = Join-Path $stage 'tls/qschannelbackend.dll'
    if (!(Test-Path -LiteralPath $tls)) {
        $null = New-Item -ItemType Directory -Force (Split-Path -Parent $tls)
        Copy-Item -LiteralPath (Join-Path $qt 'plugins/tls/qschannelbackend.dll') -Destination $tls
    }
    $pack = Join-Path $PSScriptRoot "../packaging"
    Copy-Item (Join-Path $pack "THIRD-PARTY.txt") $stage
    Copy-Item -LiteralPath (Join-Path $pack 'windows/Test-Playback.cmd') -Destination $stage
    Copy-Item -LiteralPath (Join-Path $pack 'windows/diagnostics') -Destination $stage -Recurse
    $licenses = Join-Path $stage "licenses"
    Copy-Item (Join-Path $pack "licenses") $licenses -Recurse
    $shares = Join-Path $buildPath "vcpkg_installed/x64-windows/share"
    foreach ($notice in (Get-ChildItem $shares -Recurse -Filter copyright -File)) {
        Copy-Item $notice.FullName (Join-Path $licenses ($notice.Directory.Name + ".txt"))
    }

    # The updater only owns the packaged files. Keep any user material alongside them.
    $versionLine = (Select-String -LiteralPath (Join-Path $buildPath 'CMakeCache.txt') -Pattern '^CMAKE_PROJECT_VERSION:STATIC=([0-9]+\.[0-9]+\.[0-9]+)$')
    if (!$versionLine) { throw "Cannot identify the packaged FrameViewer version" }
    $utf8 = [System.Text.UTF8Encoding]::new($false)
    [IO.File]::WriteAllText((Join-Path $stage 'FrameViewer-version.txt'), $versionLine.Matches[0].Groups[1].Value, $utf8)
    $files = @(Get-ChildItem -LiteralPath $stage -File -Recurse | ForEach-Object {
        $_.FullName.Substring($stage.Length + 1).Replace('\','/')
    })
    $files += 'FrameViewer-files.txt'
    [IO.File]::WriteAllLines((Join-Path $stage 'FrameViewer-files.txt'), [string[]]($files | Sort-Object), $utf8)

    # Replace only a previous package made by this script.
    $marker = ".frameviewer-package"
    Set-Content -Path (Join-Path $stage $marker) -Value "FrameViewer x64" -Encoding ASCII
    $previous = $null
    if (Test-Path -LiteralPath $destination) {
        if (!(Test-Path (Join-Path $destination $marker) -PathType Leaf)) {
            throw "Destination contains other files: $destination"
        }
        $previous = "$stage.previous"
        Move-Item -LiteralPath $destination -Destination $previous
    }
    try {
        Move-Item -LiteralPath $stage -Destination $destination
    } catch {
        if ($previous) { Move-Item -LiteralPath $previous -Destination $destination }
        throw
    }
    if ($previous) { Remove-Item -LiteralPath $previous -Recurse -Force }
    Write-Output $destination
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
}
