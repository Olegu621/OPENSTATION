param(
    [string]$ConfigPath = (Join-Path $PSScriptRoot 'config.json')
)

$ErrorActionPreference = 'Stop'
$script:AgentVersion = '1.1.0'
$script:LogPath = Join-Path $PSScriptRoot 'agent.log'
$script:Token = ''
$script:AllowedPrefixes = @()

function Write-AgentLog {
    param([string]$Message)
    try {
        $line = '{0:yyyy-MM-dd HH:mm:ss} {1}' -f (Get-Date), $Message
        Add-Content -LiteralPath $script:LogPath -Value $line -Encoding UTF8
        $item = Get-Item -LiteralPath $script:LogPath -ErrorAction SilentlyContinue
        if ($item -and $item.Length -gt 1MB) {
            $tail = Get-Content -LiteralPath $script:LogPath -Tail 2000 -Encoding UTF8
            Set-Content -LiteralPath $script:LogPath -Value $tail -Encoding UTF8
        }
    } catch { }
}

function Get-HeaderValue {
    param($Headers, [string]$Name)
    foreach ($key in $Headers.Keys) {
        if ([string]::Equals([string]$key, $Name, [StringComparison]::OrdinalIgnoreCase)) {
            return [string]$Headers[$key]
        }
    }
    return ''
}

function Read-HttpRequest {
    param([System.Net.Sockets.TcpClient]$Client)
    $stream = $Client.GetStream()
    $stream.ReadTimeout = 10000
    $stream.WriteTimeout = 10000
    $reader = New-Object System.IO.StreamReader($stream, [System.Text.Encoding]::ASCII, $false, 1024, $true)
    $requestLine = $reader.ReadLine()
    if ([string]::IsNullOrWhiteSpace($requestLine)) { return $null }
    $parts = $requestLine -split ' '
    if ($parts.Count -lt 2) { return $null }
    $method = $parts[0].ToUpperInvariant()
    $target = $parts[1]
    $headers = @{}
    while ($true) {
        $line = $reader.ReadLine()
        if ($null -eq $line -or $line -eq '') { break }
        $idx = $line.IndexOf(':')
        if ($idx -gt 0) {
            $headers[$line.Substring(0, $idx).Trim()] = $line.Substring($idx + 1).Trim()
        }
    }
    $contentLength = 0
    $cl = Get-HeaderValue $headers 'Content-Length'
    if ($cl) { [void][int]::TryParse($cl, [ref]$contentLength) }
    $body = ''
    if ($contentLength -gt 0) {
        $buffer = New-Object char[] $contentLength
        $read = 0
        while ($read -lt $contentLength) {
            $n = $reader.Read($buffer, $read, $contentLength - $read)
            if ($n -le 0) { break }
            $read += $n
        }
        if ($read -gt 0) { $body = -join $buffer[0..($read - 1)] }
    }
    $path = $target
    $queryString = ''
    $q = $target.IndexOf('?')
    if ($q -ge 0) {
        $path = $target.Substring(0, $q)
        $queryString = $target.Substring($q + 1)
    }
    $query = @{}
    if ($queryString) {
        foreach ($pair in $queryString.Split('&')) {
            if (-not $pair) { continue }
            $kv = $pair.Split('=', 2)
            $k = [Uri]::UnescapeDataString($kv[0])
            $v = ''
            if ($kv.Count -gt 1) { $v = [Uri]::UnescapeDataString($kv[1]) }
            $query[$k] = $v
        }
    }
    return [pscustomobject]@{
        Method  = $method
        Path    = $path
        Query   = $query
        Headers = $headers
        Body    = $body
        Stream  = $stream
    }
}

function Send-JsonResponse {
    param($Stream, [int]$StatusCode, $Payload)
    $json = $Payload | ConvertTo-Json -Compress -Depth 6
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($json)
    $reason = switch ($StatusCode) {
        200 { 'OK' }
        400 { 'Bad Request' }
        401 { 'Unauthorized' }
        403 { 'Forbidden' }
        404 { 'Not Found' }
        405 { 'Method Not Allowed' }
        500 { 'Internal Server Error' }
        default { 'OK' }
    }
    $head = "HTTP/1.1 $StatusCode $reason`r`nContent-Type: application/json; charset=utf-8`r`nContent-Length: $($bytes.Length)`r`nConnection: close`r`nCache-Control: no-store`r`n`r`n"
    $headBytes = [System.Text.Encoding]::ASCII.GetBytes($head)
    $Stream.Write($headBytes, 0, $headBytes.Length)
    $Stream.Write($bytes, 0, $bytes.Length)
    $Stream.Flush()
}

function Test-RemoteAllowed {
    param([string]$RemoteAddress)
    if ([string]::IsNullOrWhiteSpace($RemoteAddress)) { return $false }
    foreach ($prefix in $script:AllowedPrefixes) {
        if ($prefix -and $RemoteAddress.StartsWith([string]$prefix, [StringComparison]::OrdinalIgnoreCase)) {
            return $true
        }
    }
    return $false
}

if (-not (Test-Path -LiteralPath $ConfigPath)) {
    throw "Config not found: $ConfigPath"
}

$cfg = Get-Content -LiteralPath $ConfigPath -Raw -Encoding UTF8 | ConvertFrom-Json
$script:Token = [string]$cfg.token
$script:AllowedPrefixes = @($cfg.allowedPrefixes)
$port = 8765
if ($cfg.port) { $port = [int]$cfg.port }
if ([string]::IsNullOrWhiteSpace($script:Token)) {
    throw 'Empty token in config'
}

$nativeLoaded = $false
try {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PCPowerNative {
    [DllImport("powrprof.dll", SetLastError = true)]
    public static extern bool SetSuspendState(bool hibernate, bool forceCritical, bool disableWakeEvent);
}
'@
    $nativeLoaded = $true
} catch { }

$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Any, $port)
$listener.Start()
Write-AgentLog "Agent $script:AgentVersion started on port $port"

while ($true) {
    $client = $null
    $req = $null
    try {
        $client = $listener.AcceptTcpClient()
        $client.NoDelay = $true
        $remote = $client.Client.RemoteEndPoint.Address.ToString()
        $req = Read-HttpRequest -Client $client
        if ($null -eq $req) { continue }

        $path = $req.Path.TrimEnd('/')
        if ([string]::IsNullOrEmpty($path)) { $path = '/' }
        Write-AgentLog ("{0} {1} from {2}" -f $req.Method, $path, $remote)

        if (-not (Test-RemoteAllowed -RemoteAddress $remote)) {
            Send-JsonResponse -Stream $req.Stream -StatusCode 403 -Payload @{ ok = $false; error = 'remote not allowed' }
            continue
        }

        if ($path -eq '/ping') {
            Send-JsonResponse -Stream $req.Stream -StatusCode 200 -Payload @{ ok = $true; pong = $true; version = $script:AgentVersion }
            continue
        }

        $provided = Get-HeaderValue $req.Headers 'X-Auth-Token'
        if (-not $provided -and $req.Query.ContainsKey('token')) { $provided = [string]$req.Query['token'] }
        if (-not [string]::Equals($provided, $script:Token, [StringComparison]::Ordinal)) {
            Send-JsonResponse -Stream $req.Stream -StatusCode 401 -Payload @{ ok = $false; error = 'unauthorized' }
            continue
        }

        $dry = ($req.Query.ContainsKey('dry') -and [string]$req.Query['dry'] -eq '1')

        if ($path -eq '/status') {
            if ($req.Method -ne 'GET') {
                Send-JsonResponse -Stream $req.Stream -StatusCode 405 -Payload @{ ok = $false; error = 'use GET' }
                continue
            }
            $os = Get-CimInstance -ClassName Win32_OperatingSystem -ErrorAction SilentlyContinue
            $cs = Get-CimInstance -ClassName Win32_ComputerSystem -ErrorAction SilentlyContinue
            $uptimeSec = 0
            try {
                if ($os -and $os.LastBootUpTime) {
                    $boot = $os.LastBootUpTime
                    if ($boot -isnot [datetime]) {
                        $boot = [Management.ManagementDateTimeConverter]::ToDateTime($boot)
                    }
                    $uptimeSec = [int][Math]::Max(0, ((Get-Date) - $boot).TotalSeconds)
                }
            } catch { }
            $hostName = $env:COMPUTERNAME
            $userName = [string]$cs.UserName
            if ($userName) { $userName = @($userName.Split('\'))[-1] }
            $osName = ([string]$os.Caption) -replace '^(Microsoft|Майкрософт)\s+', ''
            $upText = 'меньше минуты'
            if ($uptimeSec -ge 86400) {
                $upText = '{0} д {1} ч' -f [int]($uptimeSec / 86400), [int](($uptimeSec % 86400) / 3600)
            } elseif ($uptimeSec -ge 3600) {
                $upText = '{0} ч {1} мин' -f [int]($uptimeSec / 3600), [int](($uptimeSec % 3600) / 60)
            } elseif ($uptimeSec -ge 60) {
                $upText = '{0} мин' -f [int]($uptimeSec / 60)
            }
            $message = 'Компьютер включён'
            if ($osName) { $message += ': ' + $osName }
            if ($userName) { $message += ', пользователь ' + $userName }
            $message += ', работает ' + $upText + '.'
            Send-JsonResponse -Stream $req.Stream -StatusCode 200 -Payload @{
                ok            = $true
                message       = $message
                version       = $script:AgentVersion
                host          = $hostName
                user          = $userName
                os            = $osName
                uptimeSeconds = $uptimeSec
                timestamp     = (Get-Date).ToString('o')
            }
            continue
        }

        if ($path -eq '/shutdown' -or $path -eq '/reboot' -or $path -eq '/sleep') {
            if ($req.Method -ne 'POST') {
                Send-JsonResponse -Stream $req.Stream -StatusCode 405 -Payload @{ ok = $false; error = 'use POST' }
                continue
            }
            $action = $path.TrimStart('/')
            if ($dry) {
                Send-JsonResponse -Stream $req.Stream -StatusCode 200 -Payload @{
                    ok      = $true
                    dryRun  = $true
                    action  = $action
                    message = ('Проверка пройдена: команда «{0}» принята, но ничего не выполнено.' -f $action)
                }
                continue
            }
            if ($path -eq '/sleep') {
                if ($nativeLoaded) {
                    [void][PCPowerNative]::SetSuspendState($false, $true, $false)
                } else {
                    Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\rundll32.exe') -ArgumentList 'powrprof.dll,SetSuspendState 0,1,0' -WindowStyle Hidden
                }
                Send-JsonResponse -Stream $req.Stream -StatusCode 200 -Payload @{ ok = $true; action = $action; message = 'Отправляю компьютер в сон.' }
                continue
            }

            $delay = 5
            if ($req.Query.ContainsKey('delaySec')) {
                $parsedDelay = 0
                if ([int]::TryParse([string]$req.Query['delaySec'], [ref]$parsedDelay)) {
                    $delay = [Math]::Min(600, [Math]::Max(5, $parsedDelay))
                }
            }
            $secWord = 'секунд'
            $lastDigit = $delay % 10
            $lastTwo = $delay % 100
            if ($lastDigit -eq 1 -and $lastTwo -ne 11) { $secWord = 'секунду' }
            elseif ($lastDigit -ge 2 -and $lastDigit -le 4 -and ($lastTwo -lt 12 -or $lastTwo -gt 14)) { $secWord = 'секунды' }
            $actionMsg = @{
                shutdown = ('Выключаю компьютер через {0} {1}.' -f $delay, $secWord)
                reboot   = ('Перезагружаю компьютер через {0} {1}.' -f $delay, $secWord)
            }[$action]
            $shutdownArgs = @(
                $(if ($path -eq '/shutdown') { '/s' } else { '/r' }),
                '/t', [string]$delay,
                '/c', ('"OpenStation PC Power: {0}"' -f $action)
            )
            $output = & (Join-Path $env:SystemRoot 'System32\shutdown.exe') @shutdownArgs 2>&1
            $code = $LASTEXITCODE
            if ($code -ne 0) {
                $detail = (($output | Out-String).Trim() -replace "`r?`n", ' ')
                Write-AgentLog ("shutdown.exe failed for $action (exit $code): $detail")
                Send-JsonResponse -Stream $req.Stream -StatusCode 500 -Payload @{
                    ok      = $false
                    action  = $action
                    error   = ('shutdown.exe завершился с кодом {0}' -f $code)
                    message = ('Не удалось выполнить команду: Windows вернул код {0}.' -f $code)
                }
                continue
            }
            Write-AgentLog ("scheduled $action in ${delay}s (shutdown.exe exit 0)")
            Send-JsonResponse -Stream $req.Stream -StatusCode 200 -Payload @{ ok = $true; action = $action; delaySec = $delay; message = $actionMsg }
            continue
        }

        if ($path -eq '/lock') {
            if ($req.Method -ne 'POST') {
                Send-JsonResponse -Stream $req.Stream -StatusCode 405 -Payload @{ ok = $false; error = 'use POST' }
                continue
            }
            Send-JsonResponse -Stream $req.Stream -StatusCode 200 -Payload @{ ok = $true; action = 'lock' }
            Start-Process -FilePath (Join-Path $env:SystemRoot 'System32\rundll32.exe') -ArgumentList 'user32.dll,LockWorkStation' -WindowStyle Hidden
            continue
        }

        Send-JsonResponse -Stream $req.Stream -StatusCode 404 -Payload @{ ok = $false; error = 'unknown endpoint' }
    } catch {
        Write-AgentLog ("ERROR: " + $_.Exception.Message)
        try {
            if ($client -and $client.Connected -and $req) {
                Send-JsonResponse -Stream $req.Stream -StatusCode 500 -Payload @{ ok = $false; error = 'internal error' }
            }
        } catch { }
    } finally {
        if ($client) { $client.Close() }
    }
}
