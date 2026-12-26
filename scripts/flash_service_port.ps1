<#
.SYNOPSIS
  Прошивка системных разделов (vbmeta, vendor, system) Яндекс Станции Макс (yandexstation_2)
  через 7-пиновый сервисный порт (Amlogic USB Boot / WorldCup 1B8E:C003).
.EXAMPLE
  .\scripts\flash_service_port.ps1
.EXAMPLE
  .\scripts\flash_service_port.ps1 -RomZip .\dist\OpenStationMax-ROM-v1.2.0.zip -KeepData
#>
[CmdletBinding()]
param(
    [string]$RomDir = "",
    [string]$RomZip = "",
    [string]$ReleaseRepo = "Olegu621/OPENSTATION",
    [string]$Revision = "auto",
    [switch]$WipeData,
    [switch]$KeepData,
    [switch]$SkipWipe,
    [switch]$ForceWipe,
    [switch]$InstallDriver,
    [switch]$SkipDriverCheck,
    [switch]$AfterUbt,
    [switch]$NoPause
)

[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$OutputEncoding = [System.Text.UTF8Encoding]::new($false)

$ErrorActionPreference = "Stop"
$RootDir = Split-Path -Parent $PSScriptRoot
$ServiceFlashDir = Join-Path $RootDir "service_flash"

if ($AfterUbt) {
    & (Join-Path $ServiceFlashDir "after_ubt.bat")
    exit $LASTEXITCODE
}

$MaxPartitionBytes = @{
    "vbmeta.img" = [int64]2097152
    "vendor.img" = [int64]536870912
    "system.img" = [int64]1551892480
}

function Show-ServicePortPinout {
    Write-Host ""
    Write-Host "========================================================================" -ForegroundColor Cyan
    Write-Host "  ПОДКЛЮЧЕНИЕ К 7-ПИНОВОМУ СЕРВИСНОМУ ПОРТУ (Amlogic USB Boot)" -ForegroundColor Cyan
    Write-Host "========================================================================" -ForegroundColor Cyan
    Write-Host ""
    Write-Host "  Разъём находится снизу Станции Макс под резиновой заглушкой" -ForegroundColor Gray
    Write-Host "  возле металлического радиатора. Нумерация 1..7 от разъёма AUX:" -ForegroundColor Gray
    Write-Host ""
    Write-Host "    [AUX]    1   2   3   4   5   6   7" -ForegroundColor White
    Write-Host "             #   #   #   #   #   #   #" -ForegroundColor Yellow
    Write-Host "             |   |   |           |" -ForegroundColor Gray
    Write-Host "           DATA+ |  GND ---------+   <-- замкните 6 пин на 3 (GND)" -ForegroundColor Green
    Write-Host "               DATA-                     при подключении USB и питания!" -ForegroundColor Gray
    Write-Host ""
    Write-Host "  Порядок подключения:" -ForegroundColor White
    Write-Host "    1) Подключите USB-кабель от ПК к пинам 1 (DATA+), 2 (DATA-), 3 (GND)" -ForegroundColor Gray
    Write-Host "       (питание +5V USB не подключать!)." -ForegroundColor DarkGray
    Write-Host "    2) Замкните 6 пин на 3 пин (GND) перемычкой / пинцетом." -ForegroundColor Gray
    Write-Host "    3) Вставьте USB-кабель в ПК." -ForegroundColor Gray
    Write-Host "    4) Подключите штатный блок питания к Станции Макс." -ForegroundColor Gray
    Write-Host ""
}

function Resolve-PythonForServiceFlash {
    $candidates = New-Object System.Collections.Generic.List[string]
    $embedPy = Join-Path $RootDir "tools\python-embed\python.exe"
    if (Test-Path $embedPy) { $candidates.Add($embedPy) }

    foreach ($cmdName in @("python.exe", "python3.exe", "python", "py.exe")) {
        $cmds = Get-Command $cmdName -All -ErrorAction SilentlyContinue
        foreach ($c in $cmds) {
            if ($c -and $c.Source -and ($c.Source -notmatch 'WindowsApps\\python')) {
                $candidates.Add($c.Source)
            }
        }
    }
    if ($env:LOCALAPPDATA) {
        Get-ChildItem "$env:LOCALAPPDATA\Programs\Python\Python*\python.exe" -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | ForEach-Object { $candidates.Add($_.FullName) }
    }
    foreach ($p in $candidates) {
        if (-not (Test-Path $p)) { continue }
        try {
            $ver = (& $p -c "import sys; print(sys.version_info[0])" 2>$null | Out-String).Trim()
            if ($ver -eq "3") { return (Resolve-Path $p).Path }
        } catch {}
    }

    Write-Host "Python 3 не найден — скачиваю портативный Python 3.12 Embed в tools\python-embed\..." -ForegroundColor Yellow
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $is64 = [Environment]::Is64BitOperatingSystem
    $archSlug = if ($is64) { "amd64" } else { "win32" }
    $dlUrl = "https://www.python.org/ftp/python/3.12.8/python-3.12.8-embed-$archSlug.zip"
    $toolsDir = Join-Path $RootDir "tools"
    $destDir = Join-Path $toolsDir "python-embed"
    $zipTmp = Join-Path $toolsDir "python-embed.zip"
    New-Item -ItemType Directory -Force -Path $destDir | Out-Null
    try {
        Invoke-WebRequest -Uri $dlUrl -OutFile $zipTmp -UseBasicParsing
        Expand-Archive -Path $zipTmp -DestinationPath $destDir -Force
        Remove-Item -Force $zipTmp -ErrorAction SilentlyContinue
        $pthFile = Get-ChildItem $destDir -Filter "python*._pth" | Select-Object -First 1
        if ($pthFile) {
            $lines = Get-Content $pthFile.FullName
            $newLines = foreach ($ln in $lines) {
                if ($ln.Trim() -eq "#import site") { "import site" } else { $ln }
            }
            $newLines | Set-Content -Path $pthFile.FullName -Encoding ASCII
        }
        if (Test-Path $embedPy) { return (Resolve-Path $embedPy).Path }
    } catch {
        Remove-Item -Force $zipTmp -ErrorAction SilentlyContinue
        throw "Python 3 не найден, и не удалось скачать портативный Python ($($_.Exception.Message)). Установите Python 3 с python.org и повторите."
    }
    throw "Не удалось инициализировать портативный Python."
}

function Test-WorldCupDriverInstalled {
    try {
        $drvOut = (& pnputil.exe /enum-drivers 2>$null | Out-String)
        if ($drvOut -match 'WorldCup_Device\.inf' -or $drvOut -match 'libusb-win32') {
            return $true
        }
    } catch {}
    if (Test-Path "$env:SystemRoot\System32\drivers\libusb0.sys") {
        return $true
    }
    return $false
}

function Install-WorldCupDriver {
    $installScript = Join-Path $RootDir "scripts\install_driver.ps1"
    if (-not (Test-Path $installScript)) {
        throw "Закреплённый установщик драйвера не найден: $installScript"
    }
    Write-Host "[*] Запуск автоматической установки драйвера WorldCup..." -ForegroundColor Yellow
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installScript -NoPause
    $rc = $LASTEXITCODE
    if ($rc -ne 0) {
        throw "Установка USB-драйвера завершилась с кодом $rc"
    }
}

function Test-RomDirValid {
    param([string]$Dir)
    if (-not $Dir -or -not (Test-Path $Dir)) { return $false }
    foreach ($f in @("vbmeta.img", "vendor.img", "system.img")) {
        if (-not (Test-Path (Join-Path $Dir $f))) { return $false }
    }
    return $true
}

function Verify-RomImages {
    param([string]$Dir, [object]$TrustedManifest = $null)
    if ($null -eq $TrustedManifest) { $TrustedManifest = $RepoManifest }
    $mfPath = Join-Path $Dir "rom_manifest.json"
    if (-not (Test-Path $mfPath)) { throw "Обязательный rom_manifest.json не найден: $mfPath" }
    try { $mf = Get-Content -Raw $mfPath -Encoding UTF8 | ConvertFrom-Json }
    catch { throw "rom_manifest.json повреждён или имеет неверный формат: $($_.Exception.Message)" }
    if (-not $mf.files) { throw "В rom_manifest.json отсутствует объект files" }

    foreach ($spec in @(
        @{ Key = "vbmeta"; Name = "vbmeta.img" },
        @{ Key = "vendor"; Name = "vendor.img" },
        @{ Key = "system"; Name = "system.img" }
    )) {
        $p = Join-Path $Dir $spec.Name
        if (-not (Test-Path $p)) { throw "Отсутствует образ $p" }
        $fi = Get-Item $p
        $maxSz = $MaxPartitionBytes[$spec.Name]
        if ($fi.Length -lt 4096 -or $fi.Length -gt $maxSz) {
            throw "Некорректный размер $($spec.Name): $($fi.Length) байт (макс $maxSz)"
        }
        $actualSha = (Get-FileHash -Path $p -Algorithm SHA256).Hash.ToLowerInvariant()
        $entry = $mf.files.($spec.Key)
        if (-not $entry -or [string]$entry.fileName -ne $spec.Name -or
            [string]$entry.sha256 -notmatch '^[0-9a-fA-F]{64}$' -or
            $null -eq $entry.size) {
            throw "В rom_manifest.json отсутствуют корректные fileName/size/SHA-256 для $($spec.Name)"
        }
        $expectedSha = ([string]$entry.sha256).ToLowerInvariant()
        $expectedSz = [int64]$entry.size
        if ($TrustedManifest -and $TrustedManifest.files) {
            $trustedEntry = $TrustedManifest.files.($spec.Key)
            if (-not $trustedEntry -or [string]$trustedEntry.fileName -ne $spec.Name -or
                ([string]$trustedEntry.sha256).ToLowerInvariant() -ne $expectedSha -or
                [int64]$trustedEntry.size -ne $expectedSz) {
                throw "ROM-манифест не совпадает с доверенным манифестом релиза для $($spec.Name)"
            }
        }
        if ($fi.Length -ne $expectedSz) {
            throw "Размер $($spec.Name) не совпадает с rom_manifest.json ($($fi.Length) != $expectedSz)"
        }
        if ($actualSha -ne $expectedSha) {
            throw "SHA-256 не совпадает для $($spec.Name)! Ожидалось $expectedSha, получено $actualSha"
        }
        Write-Host ("  OK: {0,-11} {1,12:N0} байт  sha256:{2}..." -f $spec.Name, $fi.Length, $actualSha.Substring(0, 16)) -ForegroundColor DarkGreen
    }
}

function Expand-RomZipWithPython {
    param([string]$ZipPath, [string]$TargetDir, [string]$PythonExe)
    Write-Host ("Распаковка {0} в {1}..." -f (Split-Path -Leaf $ZipPath), $TargetDir) -ForegroundColor Yellow
    New-Item -ItemType Directory -Force -Path $TargetDir | Out-Null
    $pyExtract = @'
import os, sys, zipfile
zp, out_dir = sys.argv[1], sys.argv[2]
allowed = {"vbmeta.img", "vendor.img", "system.img", "rom_manifest.json"}
with zipfile.ZipFile(zp, "r") as zf:
    names = set(zf.namelist())
    for req in ("vbmeta.img", "vendor.img", "system.img"):
        if req not in names:
            raise RuntimeError(f"В архиве отсутствует {req}")
    for name in zf.namelist():
        base = os.path.basename(name)
        if base in allowed and not name.endswith("/"):
            print(f"  -> {base}", flush=True)
            dst = os.path.join(out_dir, base)
            with zf.open(name, "r") as src, open(dst, "wb") as out:
                while True:
                    chunk = src.read(4 * 1024 * 1024)
                    if not chunk:
                        break
                    out.write(chunk)
print("UNZIP_OK")
'@
    $pyFile = Join-Path $TargetDir ".unzip_tmp.py"
    [System.IO.File]::WriteAllText($pyFile, $pyExtract, [System.Text.UTF8Encoding]::new($false))
    try {
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            $out = (& $PythonExe $pyFile $ZipPath $TargetDir 2>&1 | Out-String)
            $unzipRc = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $prevEap
        }
        Write-Host ($out.Trim()) -ForegroundColor Gray
        if ($unzipRc -ne 0 -or $out -notmatch "UNZIP_OK") {
            throw "Ошибка распаковки архива ${ZipPath}: $out"
        }
    } finally {
        Remove-Item -Force $pyFile -ErrorAction SilentlyContinue
    }
}

function Resolve-RomReleaseZipDownload {
    param(
        [string]$Repo,
        [string]$DestDir,
        [string]$ExpectedFileName,
        [string]$ExpectedSha256,
        [string]$ExpectedTag = "v1.6.73"
    )
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    New-Item -ItemType Directory -Force -Path $DestDir | Out-Null

    $dlUrl = $null
    $fileName = $ExpectedFileName
    $resolvedSha256 = $null
    $resolvedSize = $null
    $resolvedManifest = $null
    $resolvedManifestRaw = $null
    $apiHeaders = @{ "User-Agent" = "OpenStationMax-Flasher" }

    try {
        $releases = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases?per_page=100" -Headers $apiHeaders -UseBasicParsing -TimeoutSec 20
        foreach ($rel in $releases) {
            if ($rel.draft) { continue }
            $manifestAsset = $null
            $zipAssets = @()
            foreach ($asset in $rel.assets) {
                if ($asset.name -eq "rom_manifest.json") {
                    $manifestAsset = $asset
                } elseif ($asset.name -like "OpenStationMax-ROM-*.zip") {
                    $zipAssets += $asset
                }
            }
            if ($zipAssets.Count -eq 0) { continue }

            if ($manifestAsset -and $manifestAsset.browser_download_url) {
                try {
                    $mfResp = Invoke-WebRequest -Uri ([string]$manifestAsset.browser_download_url) -Headers $apiHeaders -UseBasicParsing -TimeoutSec 20
                    $mfText = if ($mfResp.Content -is [byte[]]) { [System.Text.Encoding]::UTF8.GetString($mfResp.Content) } else { [string]$mfResp.Content }
                    if ($mfText.Length -gt 0 -and $mfText[0] -eq [char]0xFEFF) { $mfText = $mfText.Substring(1) }
                    $remoteMf = $mfText | ConvertFrom-Json
                    if ($remoteMf -and $remoteMf.files -and $remoteMf.archive) {
                        $archName = [string]$remoteMf.archive.fileName
                        $archSha = ([string]$remoteMf.archive.sha256).Trim().ToLowerInvariant()
                        $archSize = [int64]$remoteMf.archive.size
                        $matchedZip = $zipAssets | Where-Object { $_.name -eq $archName } | Select-Object -First 1
                        if ($matchedZip -and $archSize -gt 0 -and $archSha -match '^[0-9a-f]{64}$') {
                            $dlUrl = [string]$matchedZip.browser_download_url
                            $fileName = [string]$matchedZip.name
                            $resolvedSha256 = $archSha
                            $resolvedSize = $archSize
                            $resolvedManifest = $remoteMf
                            $resolvedManifestRaw = $mfText
                            break
                        }
                    }
                } catch {}
            }

            $pinnedZip = $zipAssets | Where-Object { $ExpectedFileName -and $_.name -eq $ExpectedFileName } | Select-Object -First 1
            if ($pinnedZip) {
                $dlUrl = [string]$pinnedZip.browser_download_url
                $fileName = [string]$pinnedZip.name
                if ($pinnedZip.PSObject.Properties.Name -contains "digest" -and [string]$pinnedZip.digest -match '^sha256:([0-9a-fA-F]{64})$') {
                    $resolvedSha256 = $Matches[1].ToLowerInvariant()
                }
                if ($pinnedZip.PSObject.Properties.Name -contains "size" -and $pinnedZip.size) {
                    $resolvedSize = [int64]$pinnedZip.size
                }
                $resolvedManifest = $RepoManifest
                break
            }
        }
    } catch {}

    if (-not $dlUrl) {
        $fallbackTag = if ($ExpectedTag) { $ExpectedTag } else { "v1.6.73" }
        if (-not $fileName) { $fileName = "OpenStationMax-ROM-v1.6.73.zip" }
        $dlUrl = "https://github.com/$Repo/releases/download/$fallbackTag/$fileName"
        $resolvedManifest = $RepoManifest
    }
    if (-not $resolvedSha256 -and $ExpectedSha256 -and ($fileName -eq $ExpectedFileName)) {
        $resolvedSha256 = $ExpectedSha256.ToLowerInvariant()
    }
    if (-not $resolvedSize -and $RepoManifest -and $RepoManifest.archive -and $RepoManifest.archive.size -and ($fileName -eq $ExpectedFileName)) {
        $resolvedSize = [int64]$RepoManifest.archive.size
    }

    $finalPath = Join-Path $DestDir $fileName
    $partPath = "$finalPath.part"
    if (Test-Path $partPath) { Remove-Item -Force $partPath -ErrorAction SilentlyContinue }

    Write-Host "Скачивание сервисной прошивки с GitHub Releases..." -ForegroundColor Yellow
    Write-Host "  URL: $dlUrl" -ForegroundColor Gray

    $wc = $null
    try {
        $wc = New-Object System.Net.WebClient
        $wc.Headers.Add("User-Agent", "OpenStationMax-Flasher")
        $script:lastPct = -1
        $handler = [System.Net.DownloadProgressChangedEventHandler]{
            param($s, $e)
            $pct = $e.ProgressPercentage
            if ($pct -ne $script:lastPct -and ($pct % 5 -eq 0 -or $pct -eq 100)) {
                $script:lastPct = $pct
                $mbDone = [Math]::Round($e.BytesReceived / 1MB, 1)
                $mbTot = if ($e.TotalBytesToReceive -gt 0) { [Math]::Round($e.TotalBytesToReceive / 1MB, 1) } else { "?" }
                Write-Host ("  Загружено: {0}% ({1} / {2} МБ)" -f $pct, $mbDone, $mbTot) -ForegroundColor Gray
            }
        }
        $wc.add_DownloadProgressChanged($handler)
        $task = $wc.DownloadFileTaskAsync([Uri]$dlUrl, $partPath)
        while (-not $task.IsCompleted) { Start-Sleep -Milliseconds 250 }
        if ($task.IsFaulted) {
            throw $task.Exception.InnerException
        }
    } catch {
        Remove-Item -Force $partPath -ErrorAction SilentlyContinue
        throw "Не удалось скачать архив прошивки ($dlUrl): $($_.Exception.Message). Поместите OpenStationMax-ROM-*.zip в папку dist\ или соберите образы командой .\scripts\build_service_images.ps1"
    } finally {
        if ($null -ne $wc) { $wc.Dispose() }
    }

    if ($resolvedSize -and ((Get-Item $partPath).Length -ne $resolvedSize)) {
        $gotSz = (Get-Item $partPath).Length
        Remove-Item -Force $partPath -ErrorAction SilentlyContinue
        throw "Размер скачанного архива $fileName не совпал ($gotSz != $resolvedSize)."
    }
    if ($resolvedSha256) {
        $got = (Get-FileHash -Path $partPath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($got -ne $resolvedSha256) {
            Remove-Item -Force $partPath -ErrorAction SilentlyContinue
            throw "SHA-256 скачанного архива $fileName не совпал! Ожидалось $resolvedSha256, получено $got."
        }
        Write-Host ("  OK SHA-256 ({0}): {1}..." -f $fileName, $got.Substring(0, 16)) -ForegroundColor DarkGreen
    } else {
        Write-Host "  [!] Внешний SHA-256 релизного ZIP не передан API; проверка содержимого продолжится по rom_manifest.json." -ForegroundColor DarkYellow
    }
    Move-Item -Force $partPath $finalPath
    return [pscustomobject]@{
        Path        = $finalPath
        Manifest    = $resolvedManifest
        ManifestRaw = $resolvedManifestRaw
    }
}

function Test-UpdateOutputFailed {
    param([string]$Output, [int]$ExitCode)
    if ($ExitCode -ne 0) { return $true }
    if (-not $Output) { return $false }
    return ($Output -imatch '(?:\bERR\b|ERR\(L\d+\)|ERR:|can\s+not\s+find|cannot\s+find|no\s+\[worldcup\s+device\]|\bno\s+device\b|scan\s+usb\s+devices\s+failed|fail\s+to\s+open\s+file|\bfailed\b)')
}

function Test-UbootMmcReady {
    Push-Location $ServiceFlashDir
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = (& (Join-Path $ServiceFlashDir "update.exe") bulkcmd "mmc dev 1" 2>&1 | Out-String)
        $rc = $LASTEXITCODE
        return (-not (Test-UpdateOutputFailed -Output $out -ExitCode $rc))
    } catch {
        return $false
    } finally {
        $ErrorActionPreference = $prevEap
        Pop-Location
    }
}

function Invoke-UpdateExe {
    param([string[]]$CmdArgs, [string]$StepTitle)
    if ($StepTitle) {
        Write-Host ("  -> {0}" -f $StepTitle) -ForegroundColor Gray
    }
    $outLines = New-Object System.Collections.Generic.List[string]
    Push-Location $ServiceFlashDir
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        & (Join-Path $ServiceFlashDir "update.exe") @CmdArgs 2>&1 | ForEach-Object {
            $line = $_.ToString()
            $outLines.Add($line)
            Write-Host $line
        }
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
        Pop-Location
    }
    $combined = ($outLines -join "`n").Trim()
    if (Test-UpdateOutputFailed -Output $combined -ExitCode $rc) {
        $detail = if ($combined) { ": $combined" } else { "" }
        throw "Ошибка update.exe ($($CmdArgs -join ' ')) с кодом $rc$detail"
    }
}

Write-Host "=== OpenStation Max — Сервисная прошивка через 7-пиновый порт ===" -ForegroundColor Cyan

foreach ($req in @("aml.img", "update.exe", "boot-g12.py", "AmlLibusb.dll", "UsbRomDrv.dll")) {
    if (-not (Test-Path (Join-Path $ServiceFlashDir $req))) {
        throw "В папке service_flash\ отсутствует необходимый файл: $req"
    }
}

$PythonExe = Resolve-PythonForServiceFlash
Write-Host "Python : $PythonExe" -ForegroundColor Gray

if ($InstallDriver) {
    Install-WorldCupDriver
    exit 0
} elseif (-not $SkipDriverCheck -and -not (Test-WorldCupDriverInstalled)) {
    Write-Host "[!] USB-драйвер WorldCup (1B8E:C003) ещё не установлен в Windows." -ForegroundColor DarkYellow
    if (-not $ForceWipe) {
        $ansDrv = Read-Host "Установить драйвер WorldCup сейчас (требуются права администратора)? [Y/n]"
        if (-not $ansDrv -or $ansDrv -match '^[YyДд]') {
            Install-WorldCupDriver
        }
    } else {
        Install-WorldCupDriver
    }
}

$RepoRomDir = Join-Path $RootDir "rom"
$RepoDistDir = Join-Path $RootDir "dist"
$repoManifestPath = Join-Path $RepoRomDir "rom_manifest.json"
if (-not (Test-Path $repoManifestPath)) { throw "Доверенный rom_manifest.json отсутствует: $repoManifestPath" }
try { $RepoManifest = Get-Content -Raw $repoManifestPath -Encoding UTF8 | ConvertFrom-Json }
catch { throw "Доверенный rom_manifest.json повреждён: $($_.Exception.Message)" }
if (-not $RepoManifest.files) { throw "В доверенном rom_manifest.json отсутствует files" }

Write-Host "[1/4] Поиск и проверка образов OpenStation Max (vbmeta, vendor, system)..." -ForegroundColor Yellow

$ResolvedRomDir = $null
$TrustedManifest = $RepoManifest
$ExtractedRomDir = Join-Path $RepoDistDir "rom_extracted"
if ($RomDir) {
    if (-not (Test-Path $RomDir) -or -not (Test-RomDirValid $RomDir)) {
        throw "В папке '$RomDir' не найдены vbmeta.img, vendor.img и system.img"
    }
    $ResolvedRomDir = (Resolve-Path $RomDir).Path
    $dirManifestPath = Join-Path $ResolvedRomDir "rom_manifest.json"
    if (Test-Path $dirManifestPath) {
        try { $TrustedManifest = Get-Content -Raw $dirManifestPath -Encoding UTF8 | ConvertFrom-Json } catch {}
    }
} elseif ($RomZip) {
    if (-not (Test-Path $RomZip)) { throw "Архив не найден: $RomZip" }
    if (Test-Path $ExtractedRomDir) { Remove-Item -Recurse -Force $ExtractedRomDir }
    New-Item -ItemType Directory -Force -Path $ExtractedRomDir | Out-Null
    Expand-RomZipWithPython -ZipPath (Resolve-Path $RomZip).Path -TargetDir $ExtractedRomDir -PythonExe $PythonExe
    $ResolvedRomDir = $ExtractedRomDir
    $zipManifestPath = Join-Path $ExtractedRomDir "rom_manifest.json"
    if (Test-Path $zipManifestPath) {
        try { $TrustedManifest = Get-Content -Raw $zipManifestPath -Encoding UTF8 | ConvertFrom-Json } catch {}
    } else {
        Copy-Item -Force $repoManifestPath $zipManifestPath
    }
} elseif (Test-RomDirValid $RepoRomDir) {
    $ResolvedRomDir = $RepoRomDir
} else {
    $zipCandidates = @(
        (Get-ChildItem $RepoDistDir -Filter "OpenStationMax-ROM-*.zip" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1).FullName,
        (Get-ChildItem $RepoRomDir -Filter "OpenStationMax-ROM-*.zip" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1).FullName,
        (Get-ChildItem $RootDir -Filter "OpenStationMax-ROM-*.zip" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1).FullName,
        (Get-ChildItem (Join-Path $HOME "Downloads") -Filter "OpenStationMax-ROM-*.zip" -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1).FullName
    ) | Where-Object { $_ -and (Test-Path $_) }

    $foundZip = $zipCandidates | Select-Object -First 1
    $canReuseExtracted = $false
    if (Test-RomDirValid $ExtractedRomDir) {
        $extManifestPath = Join-Path $ExtractedRomDir "rom_manifest.json"
        $extNewest = (Get-Item $extManifestPath -ErrorAction SilentlyContinue).LastWriteTime
        $zipNewer = $foundZip -and $extNewest -and ((Get-Item $foundZip).LastWriteTime -gt $extNewest)
        $releaseManifestCache = Join-Path $RepoDistDir "rom_release_manifest.json"
        if (-not $zipNewer -and (Test-Path $extManifestPath)) {
            if (Test-Path $releaseManifestCache) {
                try {
                    $TrustedManifest = Get-Content -Raw $releaseManifestCache -Encoding UTF8 | ConvertFrom-Json
                    $canReuseExtracted = $true
                } catch {}
            } else {
                $TrustedManifest = $RepoManifest
                $canReuseExtracted = $true
            }
        }
    }

    if ($canReuseExtracted) {
        $ResolvedRomDir = $ExtractedRomDir
    } else {
        $dlManifestRaw = $null
        $fromDownload = $false
        if (-not $foundZip) {
            $expName = if ($RepoManifest -and $RepoManifest.archive -and $RepoManifest.archive.fileName) { [string]$RepoManifest.archive.fileName } else { "OpenStationMax-ROM-v1.6.73.zip" }
            $expSha = if ($RepoManifest -and $RepoManifest.archive -and $RepoManifest.archive.sha256) { [string]$RepoManifest.archive.sha256 } else { $null }
            $expTag = if ($RepoManifest -and $RepoManifest.archive -and $RepoManifest.archive.tag) { [string]$RepoManifest.archive.tag } else { "v1.6.73" }
            $dlInfo = Resolve-RomReleaseZipDownload -Repo $ReleaseRepo -DestDir $RepoDistDir -ExpectedFileName $expName -ExpectedSha256 $expSha -ExpectedTag $expTag
            $foundZip = $dlInfo.Path
            $fromDownload = $true
            if ($dlInfo.Manifest) { $TrustedManifest = $dlInfo.Manifest }
            $dlManifestRaw = $dlInfo.ManifestRaw
        }
        if (Test-Path $ExtractedRomDir) { Remove-Item -Recurse -Force $ExtractedRomDir }
        New-Item -ItemType Directory -Force -Path $ExtractedRomDir | Out-Null
        Expand-RomZipWithPython -ZipPath $foundZip -TargetDir $ExtractedRomDir -PythonExe $PythonExe
        $extManifestPath = Join-Path $ExtractedRomDir "rom_manifest.json"
        if ($dlManifestRaw) {
            [System.IO.File]::WriteAllText($extManifestPath, $dlManifestRaw, [System.Text.UTF8Encoding]::new($false))
            [System.IO.File]::WriteAllText((Join-Path $RepoDistDir "rom_release_manifest.json"), $dlManifestRaw, [System.Text.UTF8Encoding]::new($false))
        } elseif (-not (Test-Path $extManifestPath)) {
            Copy-Item -Force $repoManifestPath $extManifestPath
        } elseif (-not $fromDownload) {
            $releaseManifestCache = Join-Path $RepoDistDir "rom_release_manifest.json"
            if (Test-Path $releaseManifestCache) {
                try { $TrustedManifest = Get-Content -Raw $releaseManifestCache -Encoding UTF8 | ConvertFrom-Json } catch {}
            }
        }
        $ResolvedRomDir = $ExtractedRomDir
    }
}

Write-Host "  Образы: $ResolvedRomDir" -ForegroundColor Gray
Verify-RomImages -Dir $ResolvedRomDir -TrustedManifest $TrustedManifest

Show-ServicePortPinout

$usbPresent = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -match 'VID_1B8E&PID_C003' }
if ($usbPresent) {
    Write-Host "[+] Обнаружено устройство Amlogic USB (1B8E:C003): $($usbPresent.FriendlyName) [$($usbPresent.Status)]" -ForegroundColor Green
    if ($usbPresent.Status -ne "OK") {
        Write-Host "[!] Устройство подключено, но драйвер не активен (Status=$($usbPresent.Status)). Попробуйте переустановить драйвер WorldCup." -ForegroundColor DarkYellow
    }
} else {
    Write-Host "[*] Ожидание подключения Станции Макс в режиме USB Boot (VID_1B8E&PID_C003)..." -ForegroundColor Yellow
}

if (-not $ForceWipe -and -not $NoPause) {
    $null = Read-Host "Подключите станцию согласно схеме и нажмите Enter для начала прошивки"
}

Write-Host "[2/4] Инициализация BootROM и проверка U-Boot..." -ForegroundColor Yellow

$ubootReady = $false

# 1. Прямая проверка update.exe bulkcmd "mmc dev 1" (если U-Boot уже загружен в память или после UBT)
if (Test-UbootMmcReady) {
    Write-Host "  [✓] U-Boot уже активен на станции (mmc dev 1 OK)! Пропускаем этап загрузки aml.img." -ForegroundColor Green
    $ubootReady = $true
}

# 2. Если update.exe еще не отвечает, проверяем стадию через Python probe
if (-not $ubootReady) {
    $probeStagePy = @'
import importlib.util, os, sys
sf = sys.argv[1]
sys.path.insert(0, sf)
s = importlib.util.spec_from_file_location("bg", os.path.join(sf, "boot-g12.py"))
m = importlib.util.module_from_spec(s)
s.loader.exec_module(m)
be = m.resolve_usb_backend()
from pyamlboot import pyamlboot
d = pyamlboot.AmlogicSoC(backend=be)
try:
    d.dev.set_configuration()
except Exception:
    pass
idb = d.identify()
print("ROM=" + str(ord(idb[0])) + "." + str(ord(idb[1])))
print("STAGE=" + str(ord(idb[3])))
if len(idb) >= 6:
    print("NEED_PW=" + str(ord(idb[4])))
    print("PW_OK=" + str(ord(idb[5])))
'@
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $stageOut = ($probeStagePy | & $PythonExe - $ServiceFlashDir 2>$null | Out-String).Trim()
    } finally {
        $ErrorActionPreference = $prevEap
    }
    if ($stageOut -match 'ROM=3\.\d+' -and $stageOut -match 'STAGE=0' -and $stageOut -match 'NEED_PW=(\d+)' -and $stageOut -match 'PW_OK=(\d+)') {
        $needPw = [int]($stageOut | Select-String -Pattern 'NEED_PW=(\d+)').Matches[0].Groups[1].Value
        $pwOk = [int]($stageOut | Select-String -Pattern 'PW_OK=(\d+)').Matches[0].Groups[1].Value
        if ($needPw -notin @(0, 1) -or $pwOk -notin @(0, 1)) {
            throw "Неизвестные флаги защиты BootROM: Need Password=$needPw, Password OK=$pwOk. Передача BL2 отменена."
        }
        if ($needPw -eq 1 -and $pwOk -ne 1) {
            throw "BootROM требует пароль (Need Password=1, Password OK=$pwOk). Передача BL2 отменена; перебор образов aml.img невозможен без авторизованного загрузчика."
        }
    }
    if ($stageOut -match 'STAGE=(\d+)' -and [int]$Matches[1] -ne 0) {
        $detectedStage = $Matches[1]
        if (Test-UbootMmcReady) {
            Write-Host "  [✓] U-Boot Update уже активен (Stage=$detectedStage), пропускаем повторную загрузку aml.img." -ForegroundColor Green
            $ubootReady = $true
        }
    }
}

# 3. Если устройство находится в BootROM (Stage 0), запускаем boot-g12.py
if (-not $ubootReady) {
    Write-Host "  -> Запуск boot-g12.py (ревизия: $Revision)..." -ForegroundColor Yellow
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $bootOut = (& $PythonExe (Join-Path $ServiceFlashDir "boot-g12.py") "--revision" $Revision "--retries" "3" 2>&1 | Out-String)
        $bootExit = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prevEap
    }
    Write-Host ($bootOut.Trim()) -ForegroundColor Gray
    if ($bootExit -eq 2) {
        throw "BootROM требует парольную авторизацию (Need Password=1, Password OK=0). Передача BL2 остановлена.`n`nЛог boot-g12.py:`n$bootOut"
    }

    # Проверяем готовность после вызова boot-g12.py
    Start-Sleep -Seconds 2
    if (Test-UbootMmcReady) {
        Write-Host "  [✓] U-Boot успешно откликнулся после boot-g12.py!" -ForegroundColor Green
        $ubootReady = $true
    } elseif ($bootExit -ne 0) {
        throw "Не удалось инициализировать Amlogic USB Boot (1B8E:C003).`n`nВозможные причины:`n1) Станция не переведена в BootROM (проверьте перемычку пина 6 на пин 3 GND);`n2) Нет питания 19V или кабель Type-C не передает данные (нужны D+, D-, GND);`n3) Драйвер WorldCup Device не установлен в Диспетчере устройств Windows.`n`nЛог boot-g12.py:`n$bootOut"
    }

    if (-not $ubootReady) {
        Write-Host "  Ожидание переподключения USB-интерфейса WorldCup Update..." -ForegroundColor Gray
        Start-Sleep -Seconds 3
        $deadline = (Get-Date).AddSeconds(30)
        while ((Get-Date) -lt $deadline) {
            if (Test-UbootMmcReady) {
                Write-Host "  [✓] U-Boot успешно откликнулся после переподключения USB!" -ForegroundColor Green
                $ubootReady = $true
                break
            }
            Start-Sleep -Seconds 2
        }
        if (-not $ubootReady) {
            throw "U-Boot aml.img загрузился, но update.exe не видит WorldCup Device. Проверьте установку драйвера из service_flash\Drivers\dpinst64.exe."
        }
    }
}

$DoWipeData = $false
if ($KeepData -or $SkipWipe) {
    $DoWipeData = $false
} elseif ($WipeData -or $ForceWipe) {
    $DoWipeData = $true
} else {
    Write-Host ""
    $ansWipe = Read-Host "Очистить пользовательские разделы /data и /cache (Рекомендуется при первой прошивке и восстановлении кирпича)? [Y/n]"
    $DoWipeData = (-not $ansWipe) -or ($ansWipe -match '^[YyДд]')
}

Write-Host "[3/4] Прошивка системных разделов OpenStation Max..." -ForegroundColor Yellow
Write-Host "[!] Запись разделов не имеет автоматического rollback. Не отключайте питание." -ForegroundColor Red

$vbmetaPath = Join-Path $ResolvedRomDir "vbmeta.img"
$vendorPath = Join-Path $ResolvedRomDir "vendor.img"
$systemPath = Join-Path $ResolvedRomDir "system.img"

function Expand-BasePartitionsWithPython {
    param([string]$ZipPath, [string]$TargetDir, [string]$PythonExe)
    Write-Host ("Распаковка базовых разделов (boot/dtbo/odm/product) из {0}..." -f (Split-Path -Leaf $ZipPath)) -ForegroundColor Gray
    New-Item -ItemType Directory -Force -Path $TargetDir | Out-Null
    $pyBase = @'
import hashlib, os, sys, zipfile
zp, out_dir = sys.argv[1], sys.argv[2]
expected_archive_sha = "345cfcb654324fbaea5951ed8984e5dafd21e84acce4f63acc906cb0c5f81f19"
expected_parts = {
    "boot.img": (16777216, "d4d761b2dc1437a069363c5c8fa1415c4d286ead67bcbbc0ec7ab52a543c2261"),
    "dtbo.img": (8388608, "29a07bd6132186d223dfae0f7be4a66aa22f05a00b5e3f4df40c63c4c939f4dd"),
    "odm.img": (134217728, "5fe65b2dd1cadd01fc9220db62d95c587b1333c843dba2a32d39afa7e90c3cc4"),
    "product.img": (134217728, "809ff747c9926910dc800741b6222d7465bac7e8742d8bd62860ad50ba0dbb03"),
}
arch_sha = hashlib.sha256()
with open(zp, "rb") as src:
    for block in iter(lambda: src.read(1024 * 1024), b""):
        arch_sha.update(block)
if arch_sha.hexdigest().lower() != expected_archive_sha:
    raise RuntimeError("Контрольная сумма архива базовых разделов не совпала")
with zipfile.ZipFile(zp, "r") as zf:
    names = set(zf.namelist())
    if set(expected_parts.keys()) != names:
        raise RuntimeError(f"Неожиданный состав архива base-partitions: {sorted(names)}")
    for fn, (exp_sz, exp_sha) in expected_parts.items():
        data = zf.read(fn)
        if len(data) != exp_sz or hashlib.sha256(data).hexdigest().lower() != exp_sha:
            raise RuntimeError(f"Контрольная сумма {fn} не совпала")
        with open(os.path.join(out_dir, fn), "wb") as f:
            f.write(data)
print("BASE_OK")
'@
    $pyFile = Join-Path $TargetDir ".unzip_base.py"
    [System.IO.File]::WriteAllText($pyFile, $pyBase, [System.Text.UTF8Encoding]::new($false))
    try {
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            $out = (& $PythonExe $pyFile $ZipPath $TargetDir 2>&1 | Out-String)
            $baseRc = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $prevEap
        }
        if ($baseRc -ne 0 -or $out -notmatch "BASE_OK") {
            throw "Ошибка распаковки/проверки base-partitions: $out"
        }
    } finally {
        Remove-Item -Force $pyFile -ErrorAction SilentlyContinue
    }
}

Invoke-UpdateExe @("bulkcmd", "mmc dev 1") "Выбор eMMC (mmc dev 1)"
Invoke-UpdateExe @("bulkcmd", "store disprotect key") "Снятие защиты разделов (store disprotect key)"
$baseZipPath = Join-Path $ServiceFlashDir "OpenStationMax-base-1.99-partitions.zip"
if (Test-Path $baseZipPath) {
    $baseStageDir = Join-Path $env:TEMP ("OpenStationBase_" + [guid]::NewGuid().ToString("N"))
    try {
        Expand-BasePartitionsWithPython -ZipPath $baseZipPath -TargetDir $baseStageDir -PythonExe $PythonExe
        Invoke-UpdateExe @("mwrite", (Join-Path $baseStageDir "boot.img"), "store", "boot", "normal") "Запись базового boot"
        Invoke-UpdateExe @("mwrite", (Join-Path $baseStageDir "dtbo.img"), "store", "dtbo", "normal") "Запись базового dtbo"
        Invoke-UpdateExe @("mwrite", (Join-Path $baseStageDir "odm.img"), "store", "odm", "normal") "Запись базового odm"
        Invoke-UpdateExe @("mwrite", (Join-Path $baseStageDir "product.img"), "store", "product", "normal") "Запись базового product"
    } finally {
        Remove-Item -Recurse -Force $baseStageDir -ErrorAction SilentlyContinue
    }
}
Invoke-UpdateExe @("mwrite", $vbmetaPath, "store", "vbmeta", "normal") "Запись vbmeta (2 МБ)"
Invoke-UpdateExe @("mwrite", $vendorPath, "store", "vendor", "normal") "Запись vendor (512 МБ)"
Invoke-UpdateExe @("mwrite", $systemPath, "store", "system", "normal") "Запись system (~1.44 ГБ, подождите 1-2 минуты)"

if ($DoWipeData) {
    Write-Host "[4/4] Очистка пользовательских разделов (/data и /cache)..." -ForegroundColor Yellow
    Invoke-UpdateExe @("bulkcmd", "amlmmc erase data") "Очистка раздела data"
    Invoke-UpdateExe @("bulkcmd", "amlmmc erase cache") "Очистка раздела cache"
} else {
    Write-Host "[4/4] Завершение (/data сохранён)..." -ForegroundColor Yellow
}

Write-Host "  -> Завершающие команды after_ubt..." -ForegroundColor Yellow
& (Join-Path $ServiceFlashDir "after_ubt.bat")
if ($LASTEXITCODE -ne 0) { throw "Не все завершающие команды after_ubt выполнены (код $LASTEXITCODE)." }

Write-Host ""
Write-Host "========================================================================" -ForegroundColor Green
Write-Host "  OPENSTATION MAX УСПЕШНО ПРОШИТА В СИСТЕМНЫЕ РАЗДЕЛЫ СТАНЦИИ!" -ForegroundColor Green
Write-Host "========================================================================" -ForegroundColor Green
Write-Host ""
Write-Host "  ЧТО СДЕЛАТЬ ДАЛЬШЕ:" -ForegroundColor White
Write-Host "    1) ОБЯЗАТЕЛЬНО СНИМИТЕ перемычку с 6 пина (иначе при рестарте" -ForegroundColor Yellow
Write-Host "       колонка снова войдёт в режим сервисного порта)." -ForegroundColor Yellow
Write-Host "    2) Отключите питание Станции Макс на 3 секунды и включите заново." -ForegroundColor Gray
Write-Host "    3) Первый старт после очистки /data займёт ~60-90 секунд," -ForegroundColor Gray
Write-Host "       затем автоматически откроется Мастер настройки ТВ <-> Телефон." -ForegroundColor Gray
Write-Host ""
if (-not $ForceWipe -and -not $NoPause) {
    $ansReset = Read-Host "Если вы УЖЕ сняли перемычку с 6 пина, нажмите R + Enter для программной перезагрузки (или просто Enter для выхода)"
    if ($ansReset -match '^[Rr]') {
        Push-Location $ServiceFlashDir
        $prevEap = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            & (Join-Path $ServiceFlashDir "update.exe") bulkcmd "reset" 2>&1 | Out-Null
        } catch {}
        finally {
            $ErrorActionPreference = $prevEap
            Pop-Location
        }
    }
}
