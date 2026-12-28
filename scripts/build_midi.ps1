# Build native static Linux aarch64 openstationd + armhf midi_alice_wake for Yandex Station Midi (YNDX-00054 / cucumber).
param(
    [string]$Version = "",
    [ValidateSet("stable","beta")][string]$ReleaseTrack = "stable"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$DaemonDir = Join-Path $RepoRoot "daemon"
$BuildDir = Join-Path $DaemonDir "build-midi"
$Toolchain = Join-Path $DaemonDir "cmake\toolchain-midi-aarch64.cmake"

$MainCpp = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $DaemonDir "src\main.cpp")
$daemonVersion = [regex]::Match($MainCpp, 'kFirmwareVersion\s*=\s*"([^"]+)"').Groups[1].Value
if (-not $PSBoundParameters.ContainsKey('Version')) { $Version = $daemonVersion }
if ($Version -notmatch '^\d+\.\d+\.\d+$' -or $Version -ne $daemonVersion) {
    throw "Midi firmware version '$Version' must match kFirmwareVersion '$daemonVersion'."
}

. "$PSScriptRoot\release_track.ps1"
$release = Get-OpenStationRelease -Root $RepoRoot -Model midi -Version $Version -ReleaseTrack $ReleaseTrack
$OutDir = $release.Directory
if ($release.Track -eq "beta") { $BuildDir += "-beta" }
$ZigExe = $null
foreach ($cand in @($env:OPENSTATION_ZIG, (Get-Command zig -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1).Source, "G:\toolchains\zig-windows-x86_64-0.13.0\zig.exe")) {
    if ($cand -and (Test-Path $cand)) { $ZigExe = $cand; break }
}

if ($ZigExe) { $env:OPENSTATION_ZIG = $ZigExe }
$CC = (Get-Command aarch64-linux-musl-gcc, aarch64-linux-gnu-gcc -ErrorAction SilentlyContinue | Select-Object -First 1).Source
$ZigCcCmd = Join-Path $DaemonDir "cmake\zig-aarch64-musl-cc.cmd"
if (-not $CC -and -not ($ZigExe -and (Test-Path $ZigCcCmd))) {
    throw "No Linux aarch64 cross-compiler or Zig toolchain found."
}

$SdkRoot = if ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } elseif ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA "Android\Sdk" } else { "" }
$CmakeExe = (Get-Command cmake -ErrorAction SilentlyContinue | Select-Object -First 1).Source
if (-not $CmakeExe -and $SdkRoot) {
    $CmakeExe = Get-ChildItem -Path (Join-Path $SdkRoot "cmake") -Filter "cmake.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
}
$NinjaExe = (Get-Command ninja -ErrorAction SilentlyContinue | Select-Object -First 1).Source
if (-not $NinjaExe -and $SdkRoot) {
    $NinjaExe = Get-ChildItem -Path (Join-Path $SdkRoot "cmake") -Filter "ninja.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
}
if (-not $CmakeExe) { throw "cmake not found." }

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$CmakeArgs = @(
    "-S", $DaemonDir,
    "-B", $BuildDir,
    "-G", "Ninja",
    "-DCMAKE_TOOLCHAIN_FILE=$Toolchain",
    "-DCMAKE_BUILD_TYPE=Release",
    "-UOPENSTATION_RUST_*",
    "-DOPENSTATION_RUST_CORE=ON",
    "-DOPENSTATION_PLATFORM_MIDI=ON",
    "-DOPENSTATION_BUILD_TESTS=OFF"
)
if ($NinjaExe) { $CmakeArgs += "-DCMAKE_MAKE_PROGRAM=$NinjaExe" }

& $CmakeExe @CmakeArgs
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed for OpenStation Midi" }

& $CmakeExe --build $BuildDir --target openstationd -j 8
if ($LASTEXITCODE -ne 0) { throw "CMake build failed for OpenStation Midi" }

$Strip = (Get-Command aarch64-linux-musl-strip, aarch64-linux-gnu-strip, llvm-strip -ErrorAction SilentlyContinue | Select-Object -First 1).Source
if (-not $Strip -and $SdkRoot) {
    $Strip = Get-ChildItem -Path (Join-Path $SdkRoot "ndk") -Filter "llvm-strip.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
}
$BuiltBin = Join-Path $BuildDir "openstationd"
$DestBin = Join-Path $OutDir "openstationd"
if ($Strip) {
    & $Strip -o $DestBin $BuiltBin
    if ($LASTEXITCODE -ne 0) { throw "Failed to strip the Midi daemon" }
} else {
    Copy-Item -Force $BuiltBin $DestBin
}

# Build armhf glibc 2.36 stock «Алиса» VQE + spotter helper when Zig is present
$WakeSrc = Join-Path $release.Source "midi_alice_wake.c"
$WakeBin = Join-Path $OutDir "midi_alice_wake"
if ($release.Track -eq "beta") {
    Copy-Item -LiteralPath (Join-Path $release.Source "install_midi.sh") -Destination $OutDir -Force
    if (-not $ZigExe -or -not (Test-Path -LiteralPath $WakeSrc)) {
        Copy-Item -LiteralPath (Join-Path $release.Source "midi_alice_wake") -Destination $WakeBin -Force
    }
}
if ($ZigExe -and (Test-Path $WakeSrc)) {
    & $ZigExe cc -target arm-linux-gnueabihf.2.36 -O2 -s -o $WakeBin $WakeSrc -lm
    if ($LASTEXITCODE -ne 0) { throw "Failed to build armhf midi_alice_wake helper" }
}

$Size = (Get-Item $DestBin).Length
$Sha = (Get-FileHash $DestBin -Algorithm SHA256).Hash.ToLower()
$Now = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")

$FilesMap = [ordered]@{
    daemon = [ordered]@{
        fileName = "openstationd"
        size = $Size
        sha256 = $Sha
        url = "$($release.AssetUrl)/openstationd"
    }
}
if (Test-Path $WakeBin) {
    $WakeSize = (Get-Item $WakeBin).Length
    $WakeSha = (Get-FileHash $WakeBin -Algorithm SHA256).Hash.ToLower()
    $FilesMap["midi_alice_wake"] = [ordered]@{
        fileName = "midi_alice_wake"
        size = $WakeSize
        sha256 = $WakeSha
        url = "$($release.AssetUrl)/midi_alice_wake"
    }
}
$InstallSh = Join-Path $OutDir "install_midi.sh"
if (Test-Path $InstallSh) {
    $InstallShSize = (Get-Item $InstallSh).Length
    $InstallShSha = (Get-FileHash $InstallSh -Algorithm SHA256).Hash.ToLower()
    $FilesMap["install_script"] = [ordered]@{
        fileName = "install_midi.sh"
        size = $InstallShSize
        sha256 = $InstallShSha
        url = "$($release.AssetUrl)/install_midi.sh"
    }
}

$Manifest = [ordered]@{
    name = "OpenStation Midi"
    edition = "OpenStation Midi"
    channel = "midi"
    device = "cucumber"
    isBeta = $true
    version = $Version
    autonomous = $true
    changelog = "OpenStation Midi $Version BETA (YNDX-00054 / cucumber / Amlogic A5)"
    buildTimeUtc = $Now
    files = $FilesMap
}
if ($release.Track -eq "beta") { $Manifest["releaseTrack"] = "beta" }
$ManifestJson = ($Manifest | ConvertTo-Json -Depth 5) + "`n"
[System.IO.File]::WriteAllText((Join-Path $OutDir "manifest.json"), $ManifestJson, [System.Text.UTF8Encoding]::new($false))
Write-Host "Built OpenStation Midi $Version (BETA): $DestBin ($Size bytes, sha256=$Sha)"
