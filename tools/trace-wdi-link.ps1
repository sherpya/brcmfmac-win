# SPDX-License-Identifier: ISC
#Requires -RunAsAdministrator
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Directory, [Parameter(Mandatory)][ipaddress]$Server,
      [ValidateRange(1,65535)][int]$Port = 8080, [switch]$Reconnect)
$ErrorActionPreference = 'Stop'
if ($Server.AddressFamily -ne 'InterNetwork') { throw 'Expected an IPv4 LAN server.' }
$dest = (Get-Item -LiteralPath $Directory).FullName
$prefix = if ($Reconnect) { 'brcm-reconnect-' } else { 'brcm-link-loss-' }
$name = $prefix + (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
$run = (New-Item -ItemType Directory -Path (Join-Path $env:TEMP $name)).FullName
$txt = Join-Path $run "$name.txt"
$etl = Join-Path $run "$name.etl"
$providerFile = Join-Path $run 'providers.txt'
$sys = Join-Path $env:SystemRoot 'System32'
$pattern = 'USB\VID_0A5C&PID_BD1E\*'

function Write-Snapshot {
    "Snapshot $(Get-Date -Format o)"
    $present = @(Get-PnpDevice -PresentOnly | Where-Object InstanceId -like $pattern)
    "Present USB instances=$($present.Count)"
    foreach ($device in $present) {
        "PnP status=$($device.Status) instance=$($device.InstanceId)"
        Get-PnpDeviceProperty -InstanceId $device.InstanceId -KeyName DEVPKEY_Device_DriverVersion,DEVPKEY_Device_ProblemCode,DEVPKEY_Device_ProblemStatus |
            ForEach-Object { "$($_.KeyName)=$($_.Data)" }
    }
    foreach ($nic in @(Get-NetAdapter | Where-Object PnPDeviceID -like $pattern)) {
        "Interface=$($nic.Name) ifIndex=$($nic.ifIndex) status=$($nic.Status) media=$($nic.MediaConnectionState)"
        $leases = @(Get-NetIPAddress -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue)
        foreach ($ip in $leases) { "IPv4=$($ip.IPAddress) origin=$($ip.PrefixOrigin) state=$($ip.AddressState)" }
        Get-NetRoute -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -DestinationPrefix '0.0.0.0/0' -ErrorAction SilentlyContinue |
            ForEach-Object { "Gateway=$($_.NextHop) metric=$($_.RouteMetric)" }
        $targets = @($Server.IPAddressToString) + @((Get-NetIPConfiguration -InterfaceIndex $nic.ifIndex).IPv4DefaultGateway.NextHop)
        Get-NetNeighbor -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
            Where-Object { $_.IPAddress -in $targets } | ForEach-Object { "Neighbor=$($_.IPAddress) state=$($_.State)" }
    }
}

function Write-Probes {
    $devices = @(Get-NetAdapter | Where-Object { $_.PnPDeviceID -like $pattern -and $_.Status -eq 'Up' })
    if ($devices.Count -ne 1) { 'Skipped probes: no unique active Broadcom interface.'; return }
    $index = $devices[0].ifIndex
    $ips = @(Get-NetIPAddress -InterfaceIndex $index -AddressFamily IPv4 -ErrorAction SilentlyContinue |
        Where-Object { $_.AddressState -eq 'Preferred' -and $_.PrefixOrigin -eq 'Dhcp' })
    if ($ips.Count -ne 1) { 'Skipped probes: no unique preferred DHCP address.'; return }
    $source = $ips[0].IPAddress
    $gateway = @((Get-NetIPConfiguration -InterfaceIndex $index).IPv4DefaultGateway.NextHop)
    $targets = @(($gateway + $Server.IPAddressToString) | Where-Object { $_ } | Select-Object -Unique)
    foreach ($target in $targets) {
        $route = @(Find-NetRoute -RemoteIPAddress $target -LocalIPAddress $source -ErrorAction SilentlyContinue |
            Where-Object { $_.PSObject.Properties['DestinationPrefix'] })
        if ($route.Count -ne 1 -or $route[0].InterfaceIndex -ne $index) { "No Broadcom route to $target"; continue }
        "Ping $target from $source at $(Get-Date -Format HH:mm:ss.fff)"
        & "$sys\ping.exe" -4 -n 2 -w 1000 -S $source $target
        if ($target -eq $Server.IPAddressToString) {
            $uri = "http://${target}:$Port/download?bytes=1024"
            $result = & "$sys\curl.exe" --ipv4 --noproxy '*' --interface $source --connect-timeout 2 --max-time 5 --silent --output NUL --write-out 'HTTP=%{http_code} bytes=%{size_download} local=%{local_ip}' $uri
            "curl exit=$LASTEXITCODE $result"
        }
    }
}

function Write-History {
    $since = (Get-Date).AddHours(-1)
    foreach ($filter in @(
        @{LogName='Microsoft-Windows-WLAN-AutoConfig/Operational'; Id=8001,8002,8003,11000,11001,11002,11004,11005,11006},
        @{LogName='Microsoft-Windows-Kernel-PnP/Configuration'; Id=410,411,420},
        @{LogName='System'; Id=5002,10400,10401,10402}
    )) {
        $filter.StartTime = $since
        try {
            $events = @(Get-WinEvent -FilterHashtable $filter -MaxEvents 150 -ErrorAction Stop)
        } catch {
            if ($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') {
                "History unavailable for $($filter.LogName): $($_.Exception.Message)"
            }
            continue
        }
        foreach ($e in $events) {
            [xml]$xml = $e.ToXml()
            if ($filter.LogName -eq 'System' -and $e.ProviderName -ne 'brcmfmacwdi' -and
                !($e.ProviderName -match 'NDIS' -and $xml.Event.EventData.InnerText -match 'BCM43143|brcmfmacwdi')) { continue }
            $fields = @{}
            foreach ($f in $xml.Event.EventData.Data) { if ($f.Name) { $fields[$f.Name] = $f.'#text' } }
            if ($filter.LogName -like '*Kernel-PnP*' -and $fields.DeviceInstanceId -notlike $pattern) { continue }
            if ($filter.LogName -like '*WLAN*' -and $fields.InterfaceDescription -and $fields.InterfaceDescription -notlike '*BCM43143*') { continue }
            $details = foreach ($key in 'InterfaceGuid','Reason','ReasonCode','FailureReason','Status','Problem','ErrorCode') {
                if ($fields.ContainsKey($key)) { "$key=$($fields[$key])" }
            }
            if ($e.Id -eq 5002) { $details = @($details) + [string]$xml.Event.EventData.Binary }
            "$($e.TimeCreated.ToString('o')) $($e.ProviderName) $($e.Id) $($details -join ' ')"
        }
    }
}

function Watch-Reconnect {
    $start = Get-Date
    $answer = Read-Host 'If the Wi-Fi list is empty, refresh once and wait 15 seconds. If still empty, enter 0 here. If your network is visible, choose Connect once. Press Enter here when done'
    if ($answer -eq '0') { 'The Wi-Fi list remained empty after refresh.'; return }
    $nic = @(Get-NetAdapter | Where-Object { $_.PnPDeviceID -like $pattern -and $_.Status -eq 'Up' })
    if ($nic.Count -ne 1) { 'No active Broadcom connection after checking the Wi-Fi panel.'; return }
    $id = [guid]$nic[0].InterfaceGuid
    Write-Host 'Connected. Watching for a disconnect for up to six minutes.'
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $filter = @{LogName='Microsoft-Windows-WLAN-AutoConfig/Operational'; Id=8003; StartTime=$start}
    while ($timer.Elapsed.TotalSeconds -lt 360) {
        foreach ($event in Get-WinEvent -FilterHashtable $filter -MaxEvents 20 -ErrorAction SilentlyContinue) {
            [xml]$xml = $event.ToXml()
            $field = $xml.Event.EventData.Data | Where-Object Name -eq 'InterfaceGuid'
            if ($field -and $field.'#text' -eq $id.ToString('B')) {
                "Observed WLAN disconnect at $($event.TimeCreated.ToString('o'))."
                return
            }
        }
        Start-Sleep -Seconds 5
    }
    'Observation window ended.'
}

@('{4c6069f2-924e-419a-88ee-b5f0c3e76569} 0xffffffffffffffff 5',
  '{9580d7dd-0379-4658-9870-d5be7d52d6de} 0xffffffffffffffff 5',
  '{9c205a39-1250-487d-abd7-e831c6290539} 0xffffffffffffffff 4',
  '{36da592d-e43a-4e28-af6f-4bc57c5a11e8} 0x43 5') | Set-Content -Encoding Ascii $providerFile
$started = $false
try {
    $result = & "$sys\logman.exe" start $name -ets -o $etl -pf $providerFile -f bincirc -max 32
    $started = $LASTEXITCODE -eq 0
    if (!$started) { "Trace start: $result" | Add-Content $txt }
    Write-Snapshot | Add-Content $txt
    if ($Reconnect) {
        if (!$started) { throw 'Reconnect requires an active trace.' }
        Watch-Reconnect | Add-Content $txt
    }
    Write-Probes | Add-Content $txt
    Write-Snapshot | Add-Content $txt
} finally {
    $files = @()
    if ($started) {
        & "$sys\logman.exe" stop $name -ets | Out-Host
        if ($LASTEXITCODE -eq 0) { $files += $etl }
        else { Write-Warning "Could not finalize the ETL in $run (logman exit $LASTEXITCODE)." }
    }
    try { Write-History | Add-Content $txt }
    finally {
        if (Test-Path -LiteralPath $txt) { $files += $txt }
        foreach ($file in $files) {
            try {
                Copy-Item -LiteralPath $file -Destination (Join-Path $dest (Split-Path -Leaf $file)) -ErrorAction Stop
                Write-Host "Copied $(Split-Path -Leaf $file) to $dest"
            } catch {
                Write-Warning "Could not copy $file to $dest. Local copy: $file. $($_.Exception.Message)"
            }
        }
        Write-Host "Capture $name (local directory: $run)"
    }
}
