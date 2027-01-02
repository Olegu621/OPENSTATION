<#
.SYNOPSIS
  Сборка и упаковка автономной прошивки OpenStation Max в папку firmware/ с manifest.json и SHA-256.
.EXAMPLE
  .\scripts\build_firmware.ps1
#>
[CmdletBinding()]
param(
    [string]$Version,
    [string]$Changelog,
    [switch]$CheckVersion,
    [switch]$Clean,
    [switch]$RebuildIme,
    [switch]$BuildBridge,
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
    throw "Android SDK не найден. Установите Android SDK и задайте ANDROID_HOME (или поместите в C:\Android)."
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
    $javaCmd = Get-Command java.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($javaCmd) {
        $candidates.Add((Split-Path -Parent (Split-Path -Parent $javaCmd.Source)))
    }
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c "bin\java.exe"))) {
            return (Resolve-Path $c).Path
        }
    }
    throw "JDK 17 не найден. Установите: winget install EclipseAdoptium.Temurin.17.JDK"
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
$launcherVersion = [regex]::Match((Get-Content -Raw -Encoding UTF8 -LiteralPath "$RootDir\launcher\app\build.gradle.kts"), '(?m)^\s*versionName\s*=\s*"([^"]+)"').Groups[1].Value
if (-not $PSBoundParameters.ContainsKey('Version')) { $Version = $daemonVersion }
if ($Version -notmatch '^\d+\.\d+\.\d+$' -or $daemonVersion -ne $Version -or $launcherVersion -ne $Version) {
    throw "Версии Max не совпадают или имеют неверный формат. Служба '$daemonVersion', лаунчер '$launcherVersion', прошивка '$Version'."
}
if ($BuildBridge -and $ReleaseTrack -eq "beta") {
    throw "Параметр -BuildBridge поддерживается только для стабильного канала (manifest.json)."
}
. "$PSScriptRoot\release_track.ps1"
$release = Get-OpenStationRelease -Root $RootDir -Model max -Version $Version -ReleaseTrack $ReleaseTrack
$fwDir = $release.Directory
$manifestName = if ($release.Track -eq "beta" -or $BuildBridge) { "manifest.json" } else { "manifest-v2.json" }
if (-not $PSBoundParameters.ContainsKey('Changelog') -and (Test-Path -LiteralPath "$fwDir\$manifestName")) {
    $previous = Get-Content -Raw -Encoding UTF8 -LiteralPath "$fwDir\$manifestName" | ConvertFrom-Json
    if ($previous.version -eq $Version -and $previous.device -eq "yandexstation_2") {
        $Changelog = $previous.changelog
    }
}
if ([string]::IsNullOrWhiteSpace($Changelog)) {
    throw "Укажите -Changelog для версии $Version."
}
Write-Host "=== Сборка OpenStation Max $($release.Tag) в $fwDir ===" -ForegroundColor Cyan
if ($CheckVersion) { return }

# A bridge built after the full release may replace only the launcher. Reuse
# the pinned files and timestamp so step two is never treated as a rollback.
$pairedFull = $null
if ($BuildBridge -and (Test-Path -LiteralPath "$fwDir\manifest-v2.json")) {
    $full = Get-Content -Raw -Encoding UTF8 -LiteralPath "$fwDir\manifest-v2.json" | ConvertFrom-Json
    if ($full.version -eq $Version) {
        if ($full.device -ne "yandexstation_2" -or $full.isBeta -or !$full.buildTimeUtc) {
            throw "Invalid Max stable manifest for the bridge"
        }
        if ($RebuildIme) { throw "Rebuild the full release before building its bridge" }
        $pairedFull = $full
    }
}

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

Write-Host "SDK=$sdkRoot | JDK=$javaHome | NDK=$(Split-Path -Leaf $ndk)" -ForegroundColor Gray

$env:JAVA_HOME = $javaHome
$env:ANDROID_HOME = $sdkRoot
$env:ANDROID_SDK_ROOT = $sdkRoot
$env:ANDROID_NDK_HOME = $ndk

$buildDir = "$RootDir\daemon\build"
if ($release.Track -eq "beta") { $buildDir += "-beta" }
if ($pairedFull) {
    $daemonDir = $fwDir
    $imeSrcPath = "$fwDir\OpenStationIME.apk"
} else {
    $daemonDir = $buildDir
    if ($Clean -and (Test-Path $buildDir)) {
        Remove-Item -Recurse -Force $buildDir
    }

    # Reconfigure the release even when an older Ninja cache disabled Rust.
    Write-Host "[1/4] Конфигурирование CMake (arm64-v8a / android-28 / Release)..." -ForegroundColor Yellow
    & $cmake -S "$RootDir\daemon" -B $buildDir -G Ninja `
        "-DCMAKE_MAKE_PROGRAM=$ninja" `
        "-DCMAKE_TOOLCHAIN_FILE=$ndk\build\cmake\android.toolchain.cmake" `
        "-UOPENSTATION_RUST_*" `
        "-DOPENSTATION_RUST_CORE=ON" `
        "-DANDROID_ABI=arm64-v8a" `
        "-DANDROID_PLATFORM=android-28" `
        "-DANDROID_STL=c++_static" `
        "-DCMAKE_BUILD_TYPE=Release"
    if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }

    Write-Host "[2/4] Сборка и оптимизация размера openstationd + bootlogod (Release + strip)..." -ForegroundColor Yellow
    & $cmake --build $buildDir
    if ($LASTEXITCODE -ne 0) { throw "CMake build failed" }

    $stripExe = Get-ChildItem "$ndk\toolchains\llvm\prebuilt\*\bin\llvm-strip.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($stripExe) {
        & $stripExe.FullName --strip-unneeded "$buildDir\openstationd"
        if ($LASTEXITCODE -ne 0) { throw "llvm-strip failed" }
        if (Test-Path "$buildDir\bootlogod") {
            & $stripExe.FullName --strip-unneeded "$buildDir\bootlogod"
            if ($LASTEXITCODE -ne 0) { throw "llvm-strip bootlogod failed" }
        }
    }

    $fwImePrebuilt = "$RootDir\firmware\OpenStationIME.apk"
    $imeNeedsRebuild = $RebuildIme -or $release.Track -eq "beta" -or -not (Test-Path $fwImePrebuilt)
    if (-not $imeNeedsRebuild) {
        $prebuiltUtc = (Get-Item $fwImePrebuilt).LastWriteTimeUtc
        $newerIme = Get-ChildItem -Path "$RootDir\ime\app\src","$RootDir\ime\app\build.gradle.kts" -Recurse -File -ErrorAction SilentlyContinue |
            Where-Object { $_.LastWriteTimeUtc -gt $prebuiltUtc } | Select-Object -First 1
        if ($newerIme) {
            Write-Host "[*] Обнаружены изменения в ime/ ($($newerIme.Name)) — включаем пересборку OpenStationIME.apk" -ForegroundColor Cyan
            $imeNeedsRebuild = $true
        }
    }
    if ($imeNeedsRebuild) {
        Write-Host "[3/4] Сборка OpenStationIME и OpenStationLauncher..." -ForegroundColor Yellow
        Push-Location "$RootDir\ime"
        try {
            if ($Clean) {
                & $gradle clean assembleRelease --no-daemon --console=plain
            } else {
                & $gradle assembleRelease --no-daemon --console=plain
            }
            if ($LASTEXITCODE -ne 0) { throw "OpenStationIME Gradle build failed" }
        } finally { Pop-Location }
        $imeSrcPath = "$RootDir\ime\app\build\outputs\apk\release\app-release.apk"
    } else {
        Write-Host "[3/4] Сборка OpenStationLauncher (OpenStationIME.apk без изменений — сохранён для совместимости OTA v1.3.x)..." -ForegroundColor Yellow
        $imeSrcPath = $fwImePrebuilt
    }
}

Push-Location "$RootDir\launcher"
try {
    $bridgeProp = if ($BuildBridge) { "-PopenstationBridgeLauncher=true" } else { "-PopenstationBridgeLauncher=false" }
    if ($Clean) {
        & $gradle clean assembleRelease "-PopenstationRustSaver=true" $bridgeProp --no-daemon --console=plain
    } else {
        & $gradle assembleRelease "-PopenstationRustSaver=true" $bridgeProp --no-daemon --console=plain
    }
    if ($LASTEXITCODE -ne 0) { throw "OpenStationLauncher Gradle build failed" }
} finally { Pop-Location }

New-Item -ItemType Directory -Force -Path $fwDir | Out-Null
if (!$BuildBridge -and (Test-Path "$RootDir\mobile\app\build.gradle.kts")) {
    $mobileVer = [regex]::Match((Get-Content -Raw -Encoding UTF8 -LiteralPath "$RootDir\mobile\app\build.gradle.kts"), '(?m)^\s*versionName\s*=\s*"([^"]+)"').Groups[1].Value
    Write-Host "[3b/4] Сборка мобильного пульта OpenStationMobile v$mobileVer..." -ForegroundColor Yellow
    Push-Location "$RootDir\mobile"
    try {
        if ($Clean) {
            & $gradle clean assembleRelease --no-daemon --console=plain
        } else {
            & $gradle assembleRelease --no-daemon --console=plain
        }
        if ($LASTEXITCODE -ne 0) { throw "OpenStationMobile Gradle build failed" }
    } finally { Pop-Location }
    $mobileApkSrc = "$RootDir\mobile\app\build\outputs\apk\release\app-release.apk"
    if (Test-Path $mobileApkSrc) {
        Copy-Item -LiteralPath $mobileApkSrc -Destination "$fwDir\OpenStationMobile-$mobileVer.apk" -Force
        Copy-Item -LiteralPath $mobileApkSrc -Destination "$fwDir\OpenStationMobile.apk" -Force
    }
}

# Validate the actual Gradle output before copying any part of the firmware package.
$launcherMetadata = Get-Content -Raw -Encoding UTF8 -LiteralPath "$RootDir\launcher\app\build\outputs\apk\release\output-metadata.json" | ConvertFrom-Json
$launcherRelease = $launcherMetadata.elements | Where-Object { $_.outputFile -eq "app-release.apk" }
if ($launcherRelease.versionName -ne $Version) {
    throw "Версия ТВ-лаунчера '$($launcherRelease.versionName)' не совпадает с версией прошивки '$Version'."
}

# Home Assistant installer: a separate release asset pinned by SHA-256 inside the daemon.
$haInstaller = Get-OpenStationHaInstaller -Root $RootDir
if ($haInstaller) {
    Write-Host "  Приложите $fwDir\openstation-ha-installer к релизу $($release.Tag) (SHA-256 $($haInstaller.Sha256.Substring(0,16))...)" -ForegroundColor Gray
} else {
    Write-Host "  Home Assistant installer не закреплён: установка HA в этой сборке недоступна." -ForegroundColor Yellow
}

Write-Host "[4/4] Упаковка firmware/ и генерация manifest.json (SHA-256)..." -ForegroundColor Yellow

$launcherFileName = if ($BuildBridge) { "OpenStationLauncherBridge.apk" } else { "OpenStationLauncher.apk" }
$maxOtaBytes = if ($BuildBridge) { 32MB } else { 64MB }
$sources = @(
    @{ Key = "daemon";        FileName = "openstationd";      Src = "$daemonDir\openstationd" },
    @{ Key = "bootlogod";     FileName = "bootlogod";         Src = "$daemonDir\bootlogod" },
    @{ Key = "launcher";      FileName = $launcherFileName;   Src = "$RootDir\launcher\app\build\outputs\apk\release\app-release.apk" },
    @{ Key = "ime";           FileName = "OpenStationIME.apk"; Src = $imeSrcPath },
    # Older installers abort the firmware swap if /system/media is read-only.
    # Leave this optional asset invisible to them, including on a forced update.
    @{ Key = "optionalBootanimation"; FileName = "bootanimation.zip"; Src = "$RootDir\firmware\bootanimation.zip" },
    @{ Key = "bootlogo";      FileName = "logo.img";          Src = "$RootDir\firmware\logo.img" }
)

$filesManifest = [ordered]@{}
foreach ($s in $sources) {
    if (-not (Test-Path -LiteralPath $s.Src -PathType Leaf)) {
        throw "Не найден собранный файл: $($s.Src)"
    }
    $item = Get-Item -LiteralPath $s.Src
    if ($item.Length -eq 0) { throw "Пустой файл: $($s.Src)" }
    if ($s.Key -in @("daemon", "launcher", "ime") -and $item.Length -gt $maxOtaBytes) {
        $limitMiB = [int]($maxOtaBytes / 1MB)
        throw "OTA не примет $($s.FileName): размер превышает $limitMiB МиБ."
    }
    $hash = (Get-FileHash -LiteralPath $s.Src -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($pairedFull -and $s.Key -ne "launcher" -and $pairedFull.files.($s.Key).sha256 -ne $hash) {
        throw "Bridge component differs from the full release: $($s.FileName)"
    }
    $filesManifest[$s.Key] = [ordered]@{
        # Old Max clients download to fileName but always install OpenStationLauncher.apk.
        # Keep the separate bridge asset on GitHub and in the local staging directory.
        fileName = if ($BuildBridge -and $s.Key -eq "launcher") { "OpenStationLauncher.apk" } else { $s.FileName }
        size     = [int64]$item.Length
        sha256   = $hash
        url      = "$($release.AssetUrl)/$($s.FileName)"
    }
    Write-Host ("  + {0,-26} {1,8:N0} байт  sha256:{2}..." -f $s.FileName, $item.Length, $hash.Substring(0, 16)) -ForegroundColor Gray
}

$manifest = [ordered]@{
    name         = "OpenStation Max"
    edition      = "OpenStation Max"
    channel      = "max"
    device       = "yandexstation_2"
    isBeta       = $false
    version      = $Version
    autonomous   = $true
    changelog    = $Changelog
    buildTimeUtc = [DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    files        = $filesManifest
}

if ($pairedFull) {
    if ($pairedFull.files.launcher.sha256 -eq $filesManifest.launcher.sha256) {
        throw "The bridge must use its compact launcher"
    }
    $manifest.buildTimeUtc = ([datetime]$pairedFull.buildTimeUtc).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
}
if ($release.Track -eq "beta") { $manifest["releaseTrack"] = "beta" }
$manifestJson = ($manifest | ConvertTo-Json -Depth 6) + "`n"
# Validate the complete set before replacing the first file. Keep the old files
# on the same volume until every replacement (manifest last) has succeeded.
$stage = Join-Path $fwDir (".package-" + [guid]::NewGuid().ToString("N"))
[System.IO.Directory]::CreateDirectory($stage) | Out-Null
$published = @()
$cleanup = $true
try {
    $pending = @()
    foreach ($s in $sources) {
        $dst = Join-Path $fwDir $s.FileName
        if ([System.IO.Path]::GetFullPath($s.Src) -eq [System.IO.Path]::GetFullPath($dst)) { continue }
        $copy = Join-Path $stage $s.FileName
        Copy-Item -LiteralPath $s.Src -Destination $copy
        if ((Get-FileHash -LiteralPath $copy -Algorithm SHA256).Hash -ne $filesManifest[$s.Key].sha256) {
            throw "Файл изменился во время упаковки: $($s.FileName)"
        }
        $pending += $s.FileName
    }
    # HA is fetched on demand from the installed build's tag, outside the OTA
    # component list. Publish its pinned copy atomically with the beta package.
    if ($release.Track -eq "beta" -and $haInstaller) {
        Copy-OpenStationHaInstaller -Installer $haInstaller -Directory $stage
        $pending += $haInstaller.Name
    }
    [System.IO.File]::WriteAllText((Join-Path $stage $manifestName), $manifestJson, [System.Text.UTF8Encoding]::new($false))
    foreach ($name in ($pending + $manifestName)) {
        $src = Join-Path $stage $name
        $dst = Join-Path $fwDir $name
        if ([System.IO.File]::Exists($dst)) {
            [System.IO.File]::Replace($src, $dst, "$src.old")
        } else {
            [System.IO.File]::Move($src, $dst)
        }
        $published += $name
    }
} catch {
    $cleanup = $false
    foreach ($name in $published) {
        $dst = Join-Path $fwDir $name
        $backup = Join-Path $stage "$name.old"
        if ([System.IO.File]::Exists($backup)) {
            [System.IO.File]::Replace($backup, $dst, (Join-Path $stage "$name.failed"))
        } else {
            [System.IO.File]::Move($dst, (Join-Path $stage $name))
        }
    }
    $cleanup = $true
    throw
} finally {
    if ($cleanup) { [System.IO.Directory]::Delete($stage, $true) }
    else { Write-Warning "Резервная копия осталась в $stage" }
}

Write-Host "=== Прошивка $($release.Tag) готова в $fwDir ===" -ForegroundColor Green
