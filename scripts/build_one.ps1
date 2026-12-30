<#
.SYNOPSIS
  Сборка и упаковка прошивки OpenStation One (Beta) для Яндекс Станции 1 (YNDX-0001 / tulip-d1 / Android 6.0.1 SDK 23)
  в папку firmware/one/ с изолированным каналом обновлений "one" (manifest-v2.json + SHA-256).
.EXAMPLE
  .\scripts\build_one.ps1
#>
[CmdletBinding()]
param(
    [string]$Version,
    [string]$Changelog = "OpenStation One (Beta): нативная поддержка Яндекс Станции 1 (YNDX-0001 / tulip-d1), 32-битный звук TAS5751M, 24-LED кольцо SN3236, энкодер громкости и свой канал OTA.",
    [switch]$Clean,
    [ValidateSet("stable","beta")][string]$ReleaseTrack = "stable"
)

$ErrorActionPreference = "Stop"
$RootDir = Split-Path -Parent $PSScriptRoot

function Resolve-AndroidSdkRoot {
    $candidates = @(
        $env:ANDROID_HOME,
        $env:ANDROID_SDK_ROOT,
        "C:\Android",
        $(if ($env:LOCALAPPDATA) { Join-Path $env:LOCALAPPDATA "Android\Sdk" }),
        "C:\Android\Sdk"
    )
    foreach ($c in $candidates) {
        if ($c -and ((Test-Path (Join-Path $c "platforms")) -or (Test-Path (Join-Path $c "ndk")) -or (Test-Path (Join-Path $c "build-tools")))) {
            return (Resolve-Path $c).Path
        }
    }
    throw "Android SDK не найден."
}

function Resolve-Java17Home {
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($env:JAVA_HOME) { $candidates.Add($env:JAVA_HOME) }
    $candidates.Add("C:\Android\jdk17")
    if ($env:LOCALAPPDATA) {
        Get-ChildItem (Join-Path $env:LOCALAPPDATA "Programs") -Directory -Filter "*jdk*17*" -ErrorAction SilentlyContinue | Sort-Object Name -Descending | ForEach-Object { $candidates.Add($_.FullName) }
    }
    foreach ($dir in @("C:\Program Files\Eclipse Adoptium", "C:\Program Files\Java", "C:\Program Files\Microsoft")) {
        if (Test-Path $dir) {
            Get-ChildItem $dir -Directory -Filter "*17*" -ErrorAction SilentlyContinue | Sort-Object Name -Descending | ForEach-Object { $candidates.Add($_.FullName) }
        }
    }
    $candidates.Add("C:\Program Files\Android\Android Studio\jbr")
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c "bin\java.exe"))) {
            return (Resolve-Path $c).Path
        }
    }
    throw "JDK 17 не найден."
}

function Resolve-FirstTool {
    param([string[]]$Paths, [string]$CommandName, [string]$HelpMsg)
    foreach ($p in $Paths) {
        if ($p -and (Test-Path $p)) { return (Resolve-Path $p).Path }
    }
    if ($CommandName) {
        $cmd = Get-Command $CommandName -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cmd) { return $cmd.Source }
    }
    throw $HelpMsg
}

$daemonVersion = [regex]::Match((Get-Content -Raw -Encoding UTF8 -LiteralPath "$RootDir\daemon\src\main.cpp"), 'kFirmwareVersion\s*=\s*"([^"]+)"').Groups[1].Value
if (-not $PSBoundParameters.ContainsKey('Version')) { $Version = $daemonVersion }
if ($Version -notmatch '^\d+\.\d+\.\d+$' -or $daemonVersion -ne $Version) {
    throw "Версия прошивки '$Version' не совпадает с kFirmwareVersion '$daemonVersion'."
}

Write-Host "=== Сборка прошивки OpenStation One (Beta) v$Version (tulip-d1 / android-23) ===" -ForegroundColor Cyan

$sdkRoot = Resolve-AndroidSdkRoot
$javaHome = Resolve-Java17Home
$cmakePaths = @(Get-ChildItem "$sdkRoot\cmake\*\bin\cmake.exe" -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -ExpandProperty FullName) + @("C:\Program Files\CMake\bin\cmake.exe")
$cmake = Resolve-FirstTool -Paths $cmakePaths -CommandName "cmake.exe" -HelpMsg "CMake не найден."
$ninjaPaths = @(Get-ChildItem "$sdkRoot\cmake\*\bin\ninja.exe" -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -ExpandProperty FullName) + @(Join-Path (Split-Path -Parent $cmake) "ninja.exe")
$ninja = Resolve-FirstTool -Paths $ninjaPaths -CommandName "ninja.exe" -HelpMsg "Ninja не найден."
$ndkCandidates = @($env:ANDROID_NDK_HOME, $env:ANDROID_NDK_ROOT) + @(Get-ChildItem "$sdkRoot\ndk\*" -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -ExpandProperty FullName)
$ndk = $null
foreach ($nc in $ndkCandidates) {
    if ($nc -and (Test-Path "$nc\build\cmake\android.toolchain.cmake")) { $ndk = (Resolve-Path $nc).Path; break }
}
if (-not $ndk) { throw "Android NDK не найден в $sdkRoot\ndk\*." }
$gradlePaths = @(Get-ChildItem "C:\Android\gradle*\bin\gradle.bat" -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -ExpandProperty FullName) +
               @(Get-ChildItem "C:\Gradle\*\bin\gradle.bat" -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -ExpandProperty FullName) +
               @(Get-ChildItem "$env:USERPROFILE\.gradle\wrapper\dists\gradle-*\*\*\bin\gradle.bat" -ErrorAction SilentlyContinue | Sort-Object FullName -Descending | Select-Object -ExpandProperty FullName) +
               @("$RootDir\launcher\gradlew.bat")
$gradle = Resolve-FirstTool -Paths $gradlePaths -CommandName "gradle.bat" -HelpMsg "Gradle не найден."

. "$PSScriptRoot\release_track.ps1"
$release = Get-OpenStationRelease -Root $RootDir -Model one -Version $Version -ReleaseTrack $ReleaseTrack
$buildDir = "$RootDir\daemon\build-one"
if ($release.Track -eq "beta") { $buildDir += "-beta" }
if ($Clean -and (Test-Path $buildDir)) {
    Remove-Item -Recurse -Force $buildDir
}

# Reconfigure the release even when an older Ninja cache disabled Rust.
Write-Host "[1/3] Конфигурирование CMake (arm64-v8a / android-23 / Release)..." -ForegroundColor Yellow
& $cmake -S "$RootDir\daemon" -B $buildDir -G Ninja `
    "-DCMAKE_MAKE_PROGRAM=$ninja" `
    "-DCMAKE_TOOLCHAIN_FILE=$ndk\build\cmake\android.toolchain.cmake" `
    "-UOPENSTATION_RUST_*" `
    "-DOPENSTATION_RUST_CORE=ON" `
    "-DANDROID_ABI=arm64-v8a" `
    "-DANDROID_PLATFORM=android-23" `
    "-DANDROID_STL=c++_static" `
    "-DCMAKE_BUILD_TYPE=Release"
if ($LASTEXITCODE -ne 0) { throw "CMake configure (android-23) failed" }

Write-Host "[2/3] Сборка openstationd + bootlogod для Android 6.0.1 (SDK 23)..." -ForegroundColor Yellow
& $cmake --build $buildDir
if ($LASTEXITCODE -ne 0) { throw "CMake build (android-23) failed" }

$stripExe = Get-ChildItem "$ndk\toolchains\llvm\prebuilt\*\bin\llvm-strip.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
if ($stripExe) {
    & $stripExe.FullName --strip-unneeded "$buildDir\openstationd"
    if ($LASTEXITCODE -ne 0) { throw "llvm-strip openstationd failed" }
    if (Test-Path "$buildDir\bootlogod") {
        & $stripExe.FullName --strip-unneeded "$buildDir\bootlogod"
        if ($LASTEXITCODE -ne 0) { throw "llvm-strip bootlogod failed" }
    }
}

$env:JAVA_HOME = $javaHome
$env:ANDROID_HOME = $sdkRoot
$env:ANDROID_SDK_ROOT = $sdkRoot
$env:ANDROID_NDK_HOME = $ndk

# Both tracks share Gradle's output directory. An existing APK can belong
# to the other checkout, so let Gradle evaluate its inputs on every build.
foreach ($app in @("launcher", "ime")) {
    Push-Location (Join-Path $RootDir $app)
    try {
        $launcherArgs = if ($app -eq "launcher") { "-PopenstationRustSaver=true" }
        & $gradle assembleRelease $launcherArgs --no-daemon --console=plain
        if ($LASTEXITCODE -ne 0) { throw "Gradle build failed for $app" }
    } finally { Pop-Location }
}
$launcherApk = "$RootDir\launcher\app\build\outputs\apk\release\app-release.apk"
$imeApk = "$RootDir\ime\app\build\outputs\apk\release\app-release.apk"
$launcherMetadata = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path (Split-Path -Parent $launcherApk) "output-metadata.json") | ConvertFrom-Json
$launcherRelease = $launcherMetadata.elements | Where-Object { $_.outputFile -eq "app-release.apk" }
if ($launcherRelease.versionName -ne $Version) {
    throw "Версия ТВ-лаунчера '$($launcherRelease.versionName)' не совпадает с версией прошивки '$Version'."
}

Write-Host "[3/3] Упаковка firmware/one/ и генерация манифеста (канал one)..." -ForegroundColor Yellow
$fwOneDir = $release.Directory
if ($release.Track -eq "beta") { $haInstaller = Get-OpenStationHaInstaller -Root $RootDir }
New-Item -ItemType Directory -Force -Path $fwOneDir | Out-Null
if ($release.Track -eq "beta" -and $haInstaller) {
    Copy-OpenStationHaInstaller -Installer $haInstaller -Directory $fwOneDir
    Write-Host "  Приложите $fwOneDir\openstation-ha-installer к релизу $($release.Tag)" -ForegroundColor Gray
}

Copy-Item -LiteralPath "$buildDir\openstationd" -Destination "$fwOneDir\openstationd" -Force
Copy-Item -LiteralPath "$buildDir\bootlogod" -Destination "$fwOneDir\bootlogod" -Force
Copy-Item -LiteralPath $launcherApk -Destination "$fwOneDir\OpenStationLauncher.apk" -Force
Copy-Item -LiteralPath $imeApk -Destination "$fwOneDir\OpenStationIME.apk" -Force

foreach ($helper in @("yst1_ampd", "libyst1route.so", "libfortify_compat.so", "apply.sh", "start.sh", "boot_net.sh", "wifi.sh", "mediaserver.sh", "audio_policy.conf")) {
    if ($release.Track -eq "beta") {
        Copy-Item -LiteralPath (Join-Path $release.Source $helper) -Destination (Join-Path $fwOneDir $helper) -Force
    }
    if (-not (Test-Path -LiteralPath (Join-Path $fwOneDir $helper))) {
        throw "В firmware\one отсутствует обязательный компонент Станции 1: $helper"
    }
}

$otaSources = @(
    @{ Key = "daemon";       FileName = "openstationd";            AssetName = "one-openstationd" },
    @{ Key = "bootlogod";    FileName = "bootlogod";               AssetName = "one-bootlogod" },
    @{ Key = "launcher";     FileName = "OpenStationLauncher.apk"; AssetName = "OpenStationLauncher.apk" },
    @{ Key = "ime";          FileName = "OpenStationIME.apk";      AssetName = "OpenStationIME.apk" },
    @{ Key = "yst1_ampd";    FileName = "yst1_ampd";               AssetName = "yst1_ampd" },
    @{ Key = "libyst1route"; FileName = "libyst1route.so";         AssetName = "libyst1route.so" }
)

$filesManifest = [ordered]@{}
foreach ($s in $otaSources) {
    $path = Join-Path $fwOneDir $s.FileName
    $item = Get-Item -LiteralPath $path
    if ($item.Length -eq 0) { throw "Пустой файл: $path" }
    $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    $assetName = if ($release.Track -eq "beta") { $s.FileName } else { $s.AssetName }
    $filesManifest[$s.Key] = [ordered]@{
        fileName = $s.FileName
        size     = [int64]$item.Length
        sha256   = $hash
        url      = "$($release.AssetUrl)/$assetName"
    }
    Write-Host ("  + {0,-26} {1,8:N0} байт  sha256:{2}..." -f $s.FileName, $item.Length, $hash.Substring(0, 16)) -ForegroundColor Gray
}

$manifest = [ordered]@{
    name         = "OpenStation One"
    edition      = "OpenStation One"
    channel      = "one"
    device       = "tulip-d1"
    isBeta       = $true
    version      = $Version
    autonomous   = $true
    changelog    = $Changelog
    buildTimeUtc = [DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    files        = $filesManifest
}

if ($release.Track -eq "beta") { $manifest["releaseTrack"] = "beta" }
$manifestJson = ($manifest | ConvertTo-Json -Depth 6) + "`n"
# Keep the original Android 6 bridge intact for clients with the pre-2.0.47 installer.
$manifestName = if ($release.Track -eq "beta") { "manifest.json" } else { "manifest-v2.json" }
[System.IO.File]::WriteAllText((Join-Path $fwOneDir $manifestName), $manifestJson, [System.Text.UTF8Encoding]::new($false))

Write-Host "=== Прошивка One $($release.Tag) готова в $fwOneDir ===" -ForegroundColor Green
