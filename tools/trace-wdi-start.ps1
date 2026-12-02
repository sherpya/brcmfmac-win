# SPDX-License-Identifier: ISC
#Requires -RunAsAdministrator
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Directory, [string]$Package)
$ErrorActionPreference = 'Stop'
$destination = (Get-Item -LiteralPath $Directory).FullName
$pattern = 'USB\VID_0A5C&PID_BD1E\*'
$device = @(Get-PnpDevice -PresentOnly | Where-Object InstanceId -like $pattern)
if ($device.Count -ne 1) { throw 'Expected one present BCM43143 USB device.' }
$id = $device[0].InstanceId
$prefix = if ($Package) { 'brcm-update-' } else { 'brcm-warm-' }
$name = $prefix + (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
$run = (New-Item -ItemType Directory -Path (Join-Path $env:TEMP $name)).FullName
$report = Join-Path $run "$name.txt"
$etl = Join-Path $run "$name.etl"
$providers = Join-Path $run 'providers.txt'

function Write-DeviceState([string]$label) {
    $keys = 'DEVPKEY_Device_DriverVersion','DEVPKEY_Device_ProblemCode','DEVPKEY_Device_ProblemStatus'
    "$label $(Get-Date -Format o) $id" | Add-Content -LiteralPath $report
    foreach ($p in Get-PnpDeviceProperty -InstanceId $id -KeyName $keys -ErrorAction SilentlyContinue) {
        "$($p.KeyName)=$($p.Data)" | Add-Content -LiteralPath $report
    }
}

Write-DeviceState 'Before'
$operation = @('/restart-device', $id)
if ($Package) {
    $packageDir = Join-Path $run 'package'
    Expand-Archive -LiteralPath $Package -DestinationPath $packageDir
    $inf = Get-Item -LiteralPath (Join-Path $packageDir 'brcmfmac.inf')
    $driverVer = Select-String -LiteralPath $inf.FullName -Pattern '^\s*DriverVer\s*=\s*[^,]+,\s*([\d.]+)\s*$'
    if (@($driverVer).Count -ne 1) { throw 'Expected one DriverVer in brcmfmac.inf.' }
    $targetVersion = $driverVer.Matches[0].Groups[1].Value
    $currentVersion = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverVersion).Data
    if ($currentVersion -ne $targetVersion) {
        $operation = @('/add-driver', $inf.FullName, '/install')
    } elseif ((Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_ProblemCode).Data -eq 0) {
        Copy-Item -LiteralPath $report -Destination $destination
        Write-Host "Version $currentVersion is already active with PnP problem code 0. Saved $name.txt."
        return
    }
}
$boot = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
$filter = @{LogName='Microsoft-Windows-Kernel-PnP/Configuration'; Id=410,411; StartTime=$boot}
foreach ($event in Get-WinEvent -FilterHashtable $filter -ErrorAction SilentlyContinue) {
    [xml]$xml = $event.ToXml()
    $data = @{}
    foreach ($field in $xml.Event.EventData.Data) { $data[$field.Name] = $field.'#text' }
    if ($data.DeviceInstanceId -like $pattern) {
        "$($event.TimeCreated.ToString('o')) PnP=$($event.Id) device=$($data.DeviceInstanceId) driver=$($data.DriverName) problem=$($data.Problem) status=$($data.Status)" |
            Add-Content -LiteralPath $report
    }
}

# Collect setup packets, transfer status and device enumeration on the xHCI bus.
# The two USB providers use Default, USBError and HeadersBusTrace.
@('{4c6069f2-924e-419a-88ee-b5f0c3e76569} 0xffffffffffffffff 5',
  '{9c205a39-1250-487d-abd7-e831c6290539} 0xffffffffffffffff 4',
  '{36da592d-e43a-4e28-af6f-4bc57c5a11e8} 0x43 5',
  '{30e1d284-5d88-459c-83fd-6345b39b19ec} 0x43 5') | Set-Content -Encoding Ascii $providers
$sys = Join-Path $env:SystemRoot 'System32'
$startOutput = & "$sys\logman.exe" start $name -ets -o $etl -pf $providers -f bincirc -max 32
$startResult = $LASTEXITCODE
if ($startResult) {
    $startOutput | Add-Content -LiteralPath $report
    Copy-Item -LiteralPath $report -Destination $destination
    throw "logman start returned $startResult. $startOutput. Saved $name.txt."
}
try {
    Write-Host "Recording $name"
    & "$sys\pnputil.exe" @operation | Tee-Object -FilePath (Join-Path $run 'pnp.txt') | Out-Host
    $result = $LASTEXITCODE
    Get-Content -LiteralPath (Join-Path $run 'pnp.txt') | Add-Content -LiteralPath $report
    "PnPUtil exit=$result" | Add-Content -LiteralPath $report
    Start-Sleep -Seconds 10
    Write-DeviceState 'After'
} finally {
    & "$sys\logman.exe" stop $name -ets
    if ($LASTEXITCODE) { throw "Could not stop the USB trace. Local files: $run" }
    Copy-Item -LiteralPath $report,$etl -Destination $destination
    Write-Host "Saved $name.txt and $name.etl in $destination"
}
