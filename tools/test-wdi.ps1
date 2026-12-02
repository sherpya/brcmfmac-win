# SPDX-License-Identifier: ISC
#Requires -RunAsAdministrator
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Package, [switch]$RestartPresent)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$pkg = (Resolve-Path -LiteralPath $Package).Path
$run = New-Item -ItemType Directory -Path (Join-Path $root ('build\wdi\run-' + (Get-Date -Format 'yyyyMMdd-HHmmss')))
$etl = Join-Path $run.FullName 'probe.etl'
$sys = Join-Path $env:SystemRoot 'System32'
function Get-Dongle {
    $list = & "$sys\pnputil.exe" /enum-devices /connected
    foreach ($line in $list) {
        if ($line -match '^\s*[^:]+:\s*(USB\\VID_0A5C&PID_BD1E\\\S+)\s*$') { $Matches[1] }
    }
}
Start-Transcript -Path (Join-Path $run.FullName 'install.txt') | Out-Null
try {
    $sig = Get-AuthenticodeSignature -LiteralPath "$pkg\brcmfmacwdi.sys"
    $cat = Get-AuthenticodeSignature -LiteralPath "$pkg\brcmfmac.cat"
    if ($sig.Status -ne 'Valid' -or $cat.Status -ne 'Valid' -or
        $sig.SignerCertificate.Thumbprint -ne $cat.SignerCertificate.Thumbprint) {
        throw 'Package needs a trusted test signature.'
    }
    Start-Service WlanSvc
    $providers = Join-Path $run.FullName 'providers.txt'
    @('{4c6069f2-924e-419a-88ee-b5f0c3e76569} 0xffffffffffffffff 5',
      '{daa6a96b-f3e7-4d4d-a0d6-31a350e6a445} 0xffffffffffffffff 5') | Set-Content -Encoding Ascii $providers
    & "$sys\logman.exe" start BrcmProbe -ets -o $etl -pf $providers -ft 00:00:01
    if ($LASTEXITCODE) { throw 'ETW session did not start.' }
    try {
        if ($RestartPresent) {
            $present = @(Get-Dongle)
            if ($present.Count -ne 1) { throw 'Expected one connected BCM43143 USB device.' }
            & "$sys\pnputil.exe" /restart-device $present[0]
        } else {
            & "$sys\pnputil.exe" /add-driver "$pkg\brcmfmac.inf" /install
        }
        if ($LASTEXITCODE) { throw "PnP operation returned $LASTEXITCODE" }
        Start-Sleep -Seconds 5
        & "$sys\netsh.exe" wlan show interfaces
        & "$sys\netsh.exe" wlan show networks mode=bssid
        Start-Sleep -Seconds 30
        $devices = @(Get-Dongle)
        if ($devices.Count -ne 1) { throw 'Expected one connected BCM43143 after installation.' }
        $id = $devices[0]
        & "$sys\pnputil.exe" /enum-devices /instanceid $id /drivers
        $problem = (Get-PnpDeviceProperty -InstanceId $id -KeyName 'DEVPKEY_Device_ProblemCode').Data
        $net = @(Get-NetAdapter | Where-Object PnPDeviceID -eq $id)
        $setup = [IO.File]::ReadAllText("$env:SystemRoot\inf\setupapi.dev.log")
        $sections = [regex]::Matches($setup, '(?ms)^>>>  \[.*?(?=^>>>  \[|\z)')
        $recent = @($sections | Where-Object { $_.Value -match 'VID_0A5C&PID_BD1E' } | Select-Object -Last 4)
        [IO.File]::WriteAllText((Join-Path $run.FullName 'setupapi-device.log'), (($recent | ForEach-Object Value) -join "`r`n"))
        if ($null -eq $problem -or $problem -ne 0) { throw "BCM43143 PnP problem code: $problem" }
        if ($net.Count -ne 1) { throw 'Could not identify the WLAN interface for this USB instance.' }
        $networks = & "$sys\netsh.exe" wlan show networks mode=bssid "interface=$($net[0].Name)"
        $networks | Out-Host
        if (!($networks -match 'BSSID\s+\d+\s*:\s*(?:[0-9a-f]{2}:){5}[0-9a-f]{2}')) {
            throw 'Windows did not return a BSSID on the BCM43143 interface.'
        }
    } finally {
        & "$sys\logman.exe" stop BrcmProbe -ets
        & "$sys\tracerpt.exe" $etl -of XML -o (Join-Path $run.FullName 'probe.xml') -summary (Join-Path $run.FullName 'summary.txt') -y
        if ($LASTEXITCODE) { throw 'ETL decoding failed.' }
    }
} finally { Stop-Transcript | Out-Null }
