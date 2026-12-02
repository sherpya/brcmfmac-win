# SPDX-License-Identifier: ISC
[CmdletBinding()]
param([ipaddress]$Server, [ValidateRange(1,65535)][int]$Port = 8765,
      [ValidateRange(0,900)][int]$WaitForRouteSeconds = 0, [switch]$BindToDongle,
      [ValidateRange(65536,4194304)][int]$TransferBytes = 262144,
      [ValidateRange(0,60)][int]$DurationSeconds = 0)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$run = New-Item -ItemType Directory -Path (Join-Path $root ('build\wdi\link-' + (Get-Date -Format yyyyMMdd-HHmmss)))
function Test-DongleRoute([ipaddress]$Destination, [int]$Index) {
    $params = @{RemoteIPAddress=$Destination.IPAddressToString; ErrorAction='SilentlyContinue'}
    if ($BindToDongle) { $params.LocalIPAddress = $source }
    $route = @(Find-NetRoute @params |
        Where-Object { $_.PSObject.Properties['DestinationPrefix'] })
    return ($route.Count -eq 1 -and $route[0].InterfaceIndex -eq $Index)
}
function Confirm-DongleRoute([ipaddress]$Destination, [int]$Index) {
    if (!(Test-DongleRoute $Destination $Index)) {
        throw "The selected route to $Destination does not use the BCM43143."
    }
}
Start-Transcript -Path (Join-Path $run.FullName 'link.txt') | Out-Null
try {
    $device = @(Get-NetAdapter | Where-Object { $_.PnPDeviceID -like 'USB\VID_0A5C&PID_BD1E\*' -and $_.Status -eq 'Up' })
    if ($device.Count -ne 1) { throw 'Expected one connected BCM43143 WLAN interface.' }
    $index = $device[0].ifIndex
    $lease = @(Get-NetIPAddress -InterfaceIndex $index -AddressFamily IPv4 | Where-Object {
        $_.PrefixOrigin -eq 'Dhcp' -and $_.AddressState -eq 'Preferred' -and $_.IPAddress -notlike '169.254.*'
    })
    if ($lease.Count -ne 1) { throw 'The BCM43143 has no unique preferred IPv4 DHCP address.' }
    $source = $lease[0].IPAddress
    $config = Get-NetIPConfiguration -InterfaceIndex $index
    $gateway = @($config.IPv4DefaultGateway.NextHop)[0]
    if (!$gateway) { throw 'The BCM43143 has no IPv4 gateway.' }
    Write-Output ("Interface {0}, index {1}, DHCP {2}, gateway {3}" -f $device[0].Name,$index,$source,$gateway)
    if ($WaitForRouteSeconds) {
        $timer = [Diagnostics.Stopwatch]::StartNew()
        Write-Output 'Waiting for the BCM43143 route.'
        while (!(Test-DongleRoute $gateway $index) -or ($Server -and !(Test-DongleRoute $Server $index))) {
            if ($timer.Elapsed.TotalSeconds -ge $WaitForRouteSeconds) { throw 'Timed out waiting for the BCM43143 route.' }
            Start-Sleep -Seconds 1
        }
    }
    Confirm-DongleRoute $gateway $index
    $gatewayReplies = & "$env:SystemRoot\System32\ping.exe" -4 -n 4 -w 2000 -S $source $gateway
    $gatewayPing = $LASTEXITCODE
    $gatewayReplies | Tee-Object -FilePath (Join-Path $run.FullName 'ping-gateway.txt')
    $serverPing = 0
    if ($Server) {
        if ($Server.AddressFamily -ne 'InterNetwork') { throw 'Specify the IPv4 address of the LAN test server.' }
        Confirm-DongleRoute $Server $index
        $serverReplies = & "$env:SystemRoot\System32\ping.exe" -4 -n 4 -w 2000 -S $source $Server.IPAddressToString
        $serverPing = $LASTEXITCODE
        $serverReplies | Tee-Object -FilePath (Join-Path $run.FullName 'ping-server.txt')
        $uri = "http://$($Server.IPAddressToString):$Port"
        $size = $TransferBytes
        Write-Output ("Testing {0} bytes per direction against {1}" -f $size,$uri)
        $payload = Join-Path $run.FullName 'upload.tmp'
        $reply = Join-Path $run.FullName 'upload-reply.txt'
        $curl = "$env:SystemRoot\System32\curl.exe"
        $common = @('--ipv4','--interface',$source,'--noproxy','*','--fail','--silent','--show-error','--max-time','60')
        try {
            [IO.File]::WriteAllBytes($payload, (New-Object 'byte[]' $size))
            $localPattern = [regex]::Escape($source)
            foreach ($direction in 'Download','Upload') {
                $elapsed = 0.0
                $bytes = 0L
                do {
                    Confirm-DongleRoute $Server $index
                    if ($direction -eq 'Download') {
                        $result = & $curl @common '--output' 'NUL' '--write-out' '%{local_ip} %{size_download} %{time_total}' "$uri/download?bytes=$size"
                    } else {
                        $result = & $curl @common '--output' $reply '--data-binary' "@$payload" '--write-out' '%{local_ip} %{size_upload} %{time_total}' "$uri/upload"
                    }
                    $curlExit = $LASTEXITCODE
                    "$direction $result exit=$curlExit" | Add-Content -LiteralPath (Join-Path $run.FullName 'transfers.txt')
                    if ($curlExit -or $result -notmatch "^$localPattern $size ([0-9.]+)$") { throw "Incomplete LAN $direction ($result, curl exit $curlExit)." }
                    $seconds = [double]::Parse($Matches[1], [cultureinfo]::InvariantCulture)
                    if ($seconds -le 0 -or ($direction -eq 'Upload' -and [IO.File]::ReadAllText($reply) -ne "$size")) {
                        throw "Unconfirmed LAN $direction."
                    }
                    $elapsed += $seconds
                    $bytes += $size
                } while ($elapsed -lt $DurationSeconds)
                Write-Output ('{0} {1:N2} Mbit/s ({2} bytes in {3:N2} s)' -f $direction,($bytes * 8 / 1e6 / $elapsed),$bytes,$elapsed)
            }
        } finally {
            if (Test-Path -LiteralPath $payload) { Remove-Item -LiteralPath $payload }
        }
    }
    if ($gatewayPing -or $serverPing) { throw "Ping exit codes: gateway $gatewayPing, LAN server $serverPing." }
} finally { Stop-Transcript | Out-Null }
