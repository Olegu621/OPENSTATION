# The model controls hardware compatibility. The release track only controls
# where a matching build is published. Keep the existing stable URLs intact.
function Get-OpenStationRelease {
    param(
        [Parameter(Mandatory)][string]$Root,
        [Parameter(Mandatory)][ValidateSet("max","one","midi")][string]$Model,
        [Parameter(Mandatory)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version,
        [ValidateSet("stable","beta")][string]$ReleaseTrack = "stable"
    )
    $modelRoot = Join-Path $Root "firmware"
    if ($Model -ne "max") { $modelRoot = Join-Path $modelRoot $Model }
    $destination = $modelRoot
    $tag = "v$Version"
    if ($Model -eq "midi") { $tag += "-midi" }
    if ($ReleaseTrack -eq "beta") {
        $destination = Join-Path $modelRoot "beta"
        if ($Model -eq "one") { $tag += "-one" }
        $tag += "-beta"
        if (Test-Path -LiteralPath $destination) {
            $entry = Get-Item -LiteralPath $destination -Force
            if (-not $entry.PSIsContainer -or ($entry.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw "Expected an independent beta directory at $destination"
            }
        }
    }
    [pscustomobject]@{
        Track = $ReleaseTrack.ToLowerInvariant()
        Tag = $tag
        Directory = $destination
        Source = $modelRoot
        AssetUrl = "https://github.com/Olegu621/OPENSTATION/releases/download/$tag"
    }
}

# Home Assistant is a separate, optional release asset. Stable Android models
# share a tag, but each beta needs its own pinned installer before publication.
function Get-OpenStationHaInstaller {
    param([Parameter(Mandatory)][string]$Root)
    $header = Get-Content -Raw -Encoding UTF8 -LiteralPath (Join-Path $Root "daemon/src/net/ha_installer_pin.hpp")
    if ($header -notmatch 'kHaInstallerSha256\[\]\s*=\s*"([0-9a-f]{64}|)"') {
        throw "Cannot read kHaInstallerSha256 in ha_installer_pin.hpp."
    }
    $pin = $Matches[1]
    if (-not $pin) { return }
    $source = Join-Path $Root "firmware\openstation-ha-installer"
    if (-not (Test-Path -LiteralPath $source -PathType Leaf) -or
        (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash -ne $pin) {
        throw "Missing or mismatched firmware/openstation-ha-installer. Run scripts/build_ha_installer.ps1 and rebuild."
    }
    [pscustomobject]@{ Source = $source; Name = "openstation-ha-installer"; Sha256 = $pin }
}

function Copy-OpenStationHaInstaller {
    param([Parameter(Mandatory)]$Installer, [Parameter(Mandatory)][string]$Directory)
    $copy = Join-Path $Directory $Installer.Name
    Copy-Item -LiteralPath $Installer.Source -Destination $copy -Force
    if ((Get-FileHash -LiteralPath $copy -Algorithm SHA256).Hash -ne $Installer.Sha256) {
        throw "openstation-ha-installer changed while packaging."
    }
}
