param(
    [string]$StationUrl = '',
    [int]$Port = 8765,
    [string]$AdapterName = '',
    [string]$PcIp = '',
    [string]$Mac = '',
    [string]$Token = ''
)

$ErrorActionPreference = 'Stop'

$logDir = Join-Path $env:ProgramData 'PCPowerAgent'
New-Item -ItemType Directory -Path $logDir -Force | Out-Null
try { Start-Transcript -Path (Join-Path $logDir 'install.log') -Force | Out-Null } catch { }

function Write-Step([string]$Text) {
    Write-Host ''
    Write-Host "== $Text ==" -ForegroundColor Cyan
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw 'Запустите этот скрипт от имени администратора (UAC).'
}

$agentSource = Join-Path $PSScriptRoot 'pc-power-agent.ps1'
if (-not (Test-Path -LiteralPath $agentSource)) {
    throw "Не найден $agentSource"
}

if ([string]::IsNullOrWhiteSpace($StationUrl)) {
    $StationUrl = Read-Host 'Введите адрес станции (например http://192.168.1.50:8080, Enter — пропустить настройку станции)'
}

$adapter = $null
if (-not [string]::IsNullOrWhiteSpace($AdapterName)) {
    $adapter = Get-NetAdapter -Name $AdapterName -ErrorAction SilentlyContinue | Select-Object -First 1
} else {
    $adapter = Get-NetAdapter -Physical -ErrorAction SilentlyContinue |
        Where-Object { $_.Status -eq 'Up' -and $_.MacAddress } |
        Sort-Object @{ Expression = { if ($_.MediaType -match '802\.3') { 0 } else { 1 } } } |
        Select-Object -First 1
}
if (-not $adapter) {
    throw 'Не удалось определить активный сетевой адаптер. Укажите вручную: -AdapterName "Ethernet"'
}

if ([string]::IsNullOrWhiteSpace($PcIp)) {
    $PcIp = (Get-NetIPAddress -AddressFamily IPv4 -InterfaceIndex $adapter.ifIndex -ErrorAction SilentlyContinue |
        Where-Object { $_.IPAddress -notlike '169.254.*' -and $_.IPAddress -ne '127.0.0.1' } |
        Select-Object -First 1).IPAddress
}
if ([string]::IsNullOrWhiteSpace($PcIp)) {
    throw 'Не удалось определить IPv4-адрес адаптера. Укажите вручную: -PcIp 192.168.x.x'
}

if ([string]::IsNullOrWhiteSpace($Mac)) {
    $Mac = $adapter.MacAddress
}
if ([string]::IsNullOrWhiteSpace($Mac)) {
    throw 'Не удалось определить MAC-адрес. Укажите вручную: -Mac AA:BB:CC:DD:EE:FF'
}
$Mac = ($Mac -replace '-', ':').ToUpperInvariant()
$SubnetPrefix = ($PcIp -replace '\.\d+$', '.')
$SubnetCidr = "${SubnetPrefix}0/24"
$Broadcast = "${SubnetPrefix}255"

if ([string]::IsNullOrWhiteSpace($Token)) {
    $bytes = New-Object byte[] 24
    $rng = [Security.Cryptography.RandomNumberGenerator]::Create()
    try { $rng.GetBytes($bytes) } finally { $rng.Dispose() }
    $Token = ($bytes | ForEach-Object { $_.ToString('x2') }) -join ''
}

$targetDir = Join-Path $env:ProgramData 'PCPowerAgent'
$taskName = 'PCPowerAgent'
$ruleName = 'PCPowerAgent (OpenStation)'

Write-Step '1. Каталог агента'
New-Item -ItemType Directory -Path $targetDir -Force | Out-Null
Copy-Item -LiteralPath $agentSource -Destination (Join-Path $targetDir 'pc-power-agent.ps1') -Force

$config = [ordered]@{
    version         = '1.1.0'
    port            = $Port
    token           = $Token
    allowedPrefixes = @($SubnetPrefix, '127.0.0.1', '::1')
}
$config | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $targetDir 'config.json') -Encoding UTF8
& icacls.exe (Join-Path $targetDir 'config.json') /inheritance:r /grant:r '*S-1-5-18:F' '*S-1-5-32-544:F' | Out-Null

Write-Step '2. Firewall'
Get-NetFirewallRule -DisplayName $ruleName -ErrorAction SilentlyContinue | Remove-NetFirewallRule -ErrorAction SilentlyContinue
New-NetFirewallRule -DisplayName $ruleName -Description 'OpenStation PC power agent' `
    -Direction Inbound -Action Allow -Protocol TCP -LocalPort $Port `
    -RemoteAddress $SubnetCidr -Profile Any `
    -Program (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe') | Out-Null

Write-Step '3. Служба (задача SYSTEM при старте)'
Stop-ScheduledTask -TaskName $taskName -ErrorAction SilentlyContinue
Unregister-ScheduledTask -TaskName $taskName -Confirm:$false -ErrorAction SilentlyContinue

$action = New-ScheduledTaskAction -Execute (Join-Path $env:SystemRoot 'System32\WindowsPowerShell\v1.0\powershell.exe') `
    -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$targetDir\pc-power-agent.ps1`""
$trigger = New-ScheduledTaskTrigger -AtStartup
$taskPrincipal = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
try {
    $taskSettings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
        -StartWhenAvailable -RestartCount 999 -RestartInterval (New-TimeSpan -Minutes 1) `
        -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew
} catch {
    $taskSettings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
        -StartWhenAvailable -RestartCount 999 -RestartInterval (New-TimeSpan -Minutes 1) `
        -MultipleInstances IgnoreNew
}
Register-ScheduledTask -TaskName $taskName -Action $action -Trigger $trigger `
    -Principal $taskPrincipal -Settings $taskSettings -Force | Out-Null
Start-ScheduledTask -TaskName $taskName

Write-Step '4. Wake-on-LAN'
try {
    Set-NetAdapterAdvancedProperty -Name $adapter.Name -DisplayName 'Wake on Magic Packet' -DisplayValue 'Enabled' -ErrorAction Stop
} catch { Write-Host '  WOL Magic Packet: не удалось изменить (возможно, уже включено или не поддерживается)' }
try {
    Set-NetAdapterAdvancedProperty -Name $adapter.Name -DisplayName 'Shutdown Wake-On-Lan' -DisplayValue 'Enabled' -ErrorAction Stop
} catch { Write-Host '  Shutdown WOL: не удалось изменить (возможно, уже включено или не поддерживается)' }

Write-Step '5. Проверка агента'
$agentOk = $false
for ($i = 0; $i -lt 30; $i++) {
    Start-Sleep -Milliseconds 500
    try {
        $status = Invoke-RestMethod -Uri "http://127.0.0.1:$Port/status" -Method Get `
            -Headers @{ 'X-Auth-Token' = $Token } -TimeoutSec 2
        if ($status.ok) { $agentOk = $true; break }
    } catch { }
}
if (-not $agentOk) {
    throw "Агент не ответил на 127.0.0.1:$Port. Проверьте задачу '$taskName' и firewall."
}
Write-Host ("  Агент работает: {0} / {1}" -f $status.host, $status.os)

Write-Step '6. Dry-run выключения'
$dry = Invoke-RestMethod -Uri "http://127.0.0.1:$Port/shutdown?dry=1" -Method Post `
    -Headers @{ 'X-Auth-Token' = $Token } -TimeoutSec 5
if (-not $dry.dryRun) { throw 'Dry-run не подтвердился' }
Write-Host '  Dry-run OK'

$pluginOk = $false
if (-not [string]::IsNullOrWhiteSpace($StationUrl)) {
    Write-Step '7. Настройка встроенного плагина pc-power на станции'
    try {
        $base = $StationUrl.TrimEnd('/')
        $toggleBytes = [Text.Encoding]::UTF8.GetBytes((@{ id = 'pc-power'; enabled = $true } | ConvertTo-Json -Compress))
        Invoke-RestMethod -Uri "$base/api/plugins/toggle" -Method Post `
            -ContentType 'application/json; charset=utf-8' -Body $toggleBytes -TimeoutSec 10 | Out-Null

        $settingsBytes = [Text.Encoding]::UTF8.GetBytes((@{
            id = 'pc-power'
            settings = @{
                mac       = $Mac
                broadcast = $Broadcast
                pc_ip     = $PcIp
                port      = $Port
                token     = $Token
            }
        } | ConvertTo-Json -Depth 10 -Compress))
        Invoke-RestMethod -Uri "$base/api/plugins/settings" -Method Post `
            -ContentType 'application/json; charset=utf-8' -Body $settingsBytes -TimeoutSec 10 | Out-Null

        $statusBytes = [Text.Encoding]::UTF8.GetBytes((@{ id = 'pc-power'; actionId = 'status_now'; args = @{} } | ConvertTo-Json -Compress))
        $pluginStatus = Invoke-RestMethod -Uri "$base/api/plugins/action" -Method Post `
            -ContentType 'application/json; charset=utf-8' -Body $statusBytes -TimeoutSec 15
        $pluginOk = [bool]$pluginStatus.ok
    } catch {
        Write-Host ("  Ошибка настройки плагина: {0}" -f $_.Exception.Message) -ForegroundColor Yellow
    }
}

Write-Step 'Готово'
Write-Host ("  Адаптер:   {0}  IP {1}  MAC {2}  Broadcast {3}" -f $adapter.Name, $PcIp, $Mac, $Broadcast)
Write-Host ("  Агент:     http://{0}:{1} (разрешена подсеть {2})" -f $PcIp, $Port, $SubnetCidr)
Write-Host ("  Плагин:    {0}" -f ($(if ($pluginOk) { 'включён и проверен' } else { 'введите IP/MAC/токен вручную в веб-панели → Плагины → Питание ПК' })))
Write-Host ("  Токен:     сохранён в {0} (доступ: SYSTEM/Administrators)" -f (Join-Path $targetDir 'config.json'))
try { Stop-Transcript | Out-Null } catch { }
