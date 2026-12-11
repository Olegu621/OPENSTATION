[CmdletBinding()]
param(
    [string]$SdkRoot,
    [string]$Gradle = 'gradle.bat',
    [string]$OutputDir = (Join-Path $PSScriptRoot '..\dist\station-1')
)

$ErrorActionPreference = 'Stop'
if (-not $SdkRoot) {
    $SdkRoot = @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT, "$env:LOCALAPPDATA\Android\Sdk") |
        Where-Object { $_ -and (Test-Path -LiteralPath (Join-Path $_ 'cmake\3.22.1\bin\cmake.exe')) } |
        Select-Object -First 1
}
if (-not $SdkRoot) { throw 'Android SDK with CMake 3.22.1 was not found. Use -SdkRoot.' }
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$nativeBuild = Join-Path $repo 'daemon\build-yst1'
$launcher = Join-Path $repo 'launcher'
$ndk = Join-Path $SdkRoot 'ndk\26.3.11579264'
$cmake = Join-Path $SdkRoot 'cmake\3.22.1\bin\cmake.exe'
$ninja = Join-Path $SdkRoot 'cmake\3.22.1\bin\ninja.exe'
$strip = Join-Path $ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\llvm-strip.exe'
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
if ($output.TrimEnd('\') -ieq (Join-Path $repo 'firmware')) {
    throw 'Station 1 packages must use a separate output directory from the Max OTA feed.'
}

function Invoke-Tool([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Build command failed ($LASTEXITCODE): $Tool" }
}

$env:ANDROID_HOME = $SdkRoot
Invoke-Tool $cmake @('-S', (Join-Path $repo 'daemon'), '-B', $nativeBuild, '-G', 'Ninja',
    "-DCMAKE_MAKE_PROGRAM=$ninja", "-DCMAKE_TOOLCHAIN_FILE=$ndk\build\cmake\android.toolchain.cmake",
    '-DANDROID_ABI=arm64-v8a', '-DANDROID_PLATFORM=android-23', '-DANDROID_STL=c++_static',
    '-DCMAKE_BUILD_TYPE=Release', '-DOPENSTATION_STATION_1=ON')
Invoke-Tool $cmake @('--build', $nativeBuild, '--target', 'openstationd', '--parallel', '4')
Invoke-Tool $Gradle @('-p', $launcher, '-PopenstationStation1=true', ':app:testDebugUnitTest',
    ':app:assembleRelease', '--console=plain')

$match = Select-String -LiteralPath (Join-Path $repo 'daemon\src\main.cpp') -Pattern 'kFirmwareVersion = "([0-9.]+)"' |
    Select-Object -First 1
if (-not $match) { throw 'Could not determine firmware version.' }
$version = $match.Matches[0].Groups[1].Value
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('openstation-yst1-build-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
    $files = [ordered]@{
        'openstationd-yst1' = Join-Path $nativeBuild 'openstationd'
        'OpenStationLauncher-YST1.apk' = Join-Path $launcher 'app\build\outputs\apk\release\app-release.apk'
    }
    foreach ($name in $files.Keys) {
        Copy-Item -LiteralPath $files[$name] -Destination (Join-Path $tmp $name)
    }
    Invoke-Tool $strip @('--strip-unneeded', (Join-Path $tmp 'openstationd-yst1'))
    foreach ($name in 'station1-adb.ps1','upgrade-daemon.sh') {
        Copy-Item -LiteralPath (Join-Path $repo "station1\$name") -Destination $tmp
    }
    $checksums = [ordered]@{}
    foreach ($name in @($files.Keys) + @('upgrade-daemon.sh')) {
        $path = Join-Path $tmp $name
        $checksums[$name] = [ordered]@{
            sha256 = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
            size = (Get-Item -LiteralPath $path).Length
        }
    }
    $manifest = [ordered]@{
        device = 'tulip-d1'
        sdk = 23
        abi = 'arm64-v8a'
        channel = 'station-1'
        version = $version
        files = $checksums
    }
    [IO.File]::WriteAllText((Join-Path $tmp 'manifest.station1.json'),
        (($manifest | ConvertTo-Json -Depth 4) + "`n"), [Text.UTF8Encoding]::new($false))
    New-Item -ItemType Directory -Force -Path $output | Out-Null
    $archive = Join-Path $output "OpenStation-YST1-$version-dev.zip"
    Compress-Archive -Path (Join-Path $tmp '*') -DestinationPath $archive -Force
    Write-Output $archive
} finally {
    # This path is an absolute, unique child of the system temp directory created above.
    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    $resolved = (Resolve-Path -LiteralPath $tmp).Path
    if ($resolved.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -and
        (Split-Path -Leaf $resolved) -like 'openstation-yst1-build-*') {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
