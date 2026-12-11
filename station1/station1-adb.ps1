[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidatePattern('^[a-zA-Z0-9][a-zA-Z0-9._:-]{0,127}$')]
    [string]$Serial,
    [ValidateSet('Check', 'Probe', 'UpgradeDaemon', 'RollbackDaemon', 'InstallLauncher')]
    [string]$Action = 'Check',
    [string]$Adb = 'adb.exe'
)

$ErrorActionPreference = 'Stop'

function Invoke-Adb([string[]]$Arguments) {
    $result = & $Adb @Arguments
    if ($LASTEXITCODE -ne 0) { throw "ADB failed (exit $LASTEXITCODE): $($result -join ' ')" }
    $result
}

function Read-Device([string]$Command) {
    ((Invoke-Adb @('-s', $Serial, 'shell', $Command)) -join "`n").Trim()
}

function Test-PackageFile($Manifest, [string]$Name) {
    $file = Join-Path $PSScriptRoot $Name
    $property = $Manifest.files.PSObject.Properties[$Name]
    if (-not $property -or -not (Test-Path -LiteralPath $file -PathType Leaf)) {
        throw "Package file missing: $Name"
    }
    $expected = $property.Value
    if ((Get-Item -LiteralPath $file).Length -ne $expected.size -or
        (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $expected.sha256) {
        throw "Package file failed verification: $Name"
    }
    $file
}

if ($Serial.Contains(':')) { Invoke-Adb @('connect', $Serial) | Out-Host }
if (((Invoke-Adb @('-s', $Serial, 'get-state')) -join "`n").Trim() -ne 'device') {
    throw "ADB session is offline or unauthorized: $Serial"
}
$device = Read-Device 'getprop ro.product.device'
$sdk = Read-Device 'getprop ro.build.version.sdk'
if ($device -cne 'tulip-d1' -or $sdk -ne '23') {
    throw "Expected Yandex Station 1 (tulip-d1, SDK 23); found '$device', SDK '$sdk'."
}
if ((Read-Device 'test -x /system/bin/linker64 && echo YST1_LINKER64') -ne 'YST1_LINKER64') {
    throw 'Station does not provide the Android 64-bit linker.'
}

$daemon = '/data/local/openstation/bin/openstationd'
$installed = (Read-Device "test -x $daemon && echo YST1_INSTALLED") -eq 'YST1_INSTALLED'
Write-Host "Verified $device / SDK $sdk ($Serial). Existing Station 1 daemon layout: $installed."
if ($Action -eq 'Check') { return }

$manifestFile = Join-Path $PSScriptRoot 'manifest.station1.json'
$manifest = Get-Content -LiteralPath $manifestFile -Raw | ConvertFrom-Json
if ($manifest.device -cne 'tulip-d1' -or $manifest.sdk -ne 23 -or
    $manifest.abi -cne 'arm64-v8a' -or $manifest.channel -cne 'station-1') {
    throw 'Expected an OpenStation 1 package.'
}

if ($Action -eq 'InstallLauncher') {
    $apk = Test-PackageFile $manifest 'OpenStationLauncher-YST1.apk'
    $result = Invoke-Adb @('-s', $Serial, 'install', '-r', $apk)
    if ('Success' -notin $result.Trim()) { throw "Launcher installation failed: $($result -join ' ')" }
    $result | Out-Host
    return
}

$root = ''
if ($Action -in @('UpgradeDaemon','RollbackDaemon')) {
    if (-not $installed) { throw 'The experimental daemon update requires an existing Station 1 port.' }
    if ((Read-Device 'id -u') -ne '0') {
        if ((Read-Device 'su 0 id -u') -ne '0') { throw 'Existing root ADB or an authorized su 0 shell is required.' }
        $root = 'su 0 '
    }
}

$stage = '/data/local/tmp/openstation-yst1-' + [guid]::NewGuid().ToString('N')
try {
    if ((Read-Device "mkdir -m 700 $stage && echo YST1_STAGE") -ne 'YST1_STAGE') {
        throw 'Could not create the staging directory.'
    }
    if ($Action -ne 'RollbackDaemon') {
        $payload = Test-PackageFile $manifest 'openstationd-yst1'
        Invoke-Adb @('-s', $Serial, 'push', $payload, "$stage/openstationd") | Out-Host
        if ((Read-Device "chmod 700 $stage/openstationd && $stage/openstationd --device-target") -cne 'tulip-d1') {
            throw 'The daemon could not execute or reports the wrong device target.'
        }
        $version = Read-Device "$stage/openstationd --version"
        if ($version -cne "openstationd $($manifest.version)") { throw "Unexpected daemon version: $version" }
        Write-Host $version
    }
    if ($Action -eq 'Probe') { return }

    $script = Test-PackageFile $manifest 'upgrade-daemon.sh'
    Invoke-Adb @('-s', $Serial, 'push', $script, "$stage/upgrade-daemon.sh") | Out-Host
    $mode = if ($Action -eq 'RollbackDaemon') { 'rollback' } else { 'upgrade' }
    $result = Read-Device "${root}/system/bin/sh $stage/upgrade-daemon.sh $mode"
    if ('YST1_OK' -notin ($result -split '\r?\n')) { throw "Daemon update failed: $result" }
    Write-Host 'Daemon files updated. Reboot separately when you are ready.'
} finally {
    & $Adb -s $Serial shell "rm -rf $stage" | Out-Null
}
