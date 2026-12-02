# SPDX-License-Identifier: ISC
#Requires -RunAsAdministrator
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Directory, [switch]$Stop, [switch]$RetryLastProfile)
$ErrorActionPreference = 'Stop'
$run = (Resolve-Path -LiteralPath $Directory).Path
$etl = Join-Path $run 'station.etl'
$sys = Join-Path $env:SystemRoot 'System32'
if ($Stop) {
    & "$sys\logman.exe" stop BrcmStation -ets
    if ($LASTEXITCODE) { throw 'Could not stop the station trace.' }
    & "$sys\tracerpt.exe" $etl -of XML -o (Join-Path $run 'station.xml') -summary (Join-Path $run 'summary.txt') -y
    if ($LASTEXITCODE) { throw 'Could not decode the station trace.' }
    return
}
if (Test-Path -LiteralPath $etl) { throw 'Choose a new directory for the capture.' }
$providers = Join-Path $run 'providers.txt'
@('{4c6069f2-924e-419a-88ee-b5f0c3e76569} 0xffffffffffffffff 5',
  '{9580d7dd-0379-4658-9870-d5be7d52d6de} 0xffffffffffffffff 4') | Set-Content -Encoding Ascii $providers
& "$sys\logman.exe" start BrcmStation -ets -o $etl -f bincirc -max 16 -ft 00:00:01 -pf $providers
if ($LASTEXITCODE) { throw 'Could not start the station trace.' }
if ($RetryLastProfile) {
    $device = @(Get-NetAdapter | Where-Object InterfaceDescription -like 'Broadcom BCM43143*brcmfmac WDI*')
    if ($device.Count -ne 1) { throw 'Expected one BCM43143 WLAN interface.' }
    $profiles = & "$sys\netsh.exe" wlan show profiles "interface=$($device[0].Name)"
    $events = Get-WinEvent -FilterHashtable @{LogName='Microsoft-Windows-WLAN-AutoConfig/Operational';ID=8000} -MaxEvents 20 -ErrorAction SilentlyContinue
    foreach ($event in $events) {
        [xml]$xml = $event.ToXml()
        $fields = @{}
        foreach ($field in $xml.Event.EventData.Data) { $fields[$field.Name] = $field.'#text' }
        if ($fields.InterfaceGuid -eq $device[0].InterfaceGuid -and $fields.ProfileName -and
            ($profiles -match (':\s*' + [regex]::Escape($fields.ProfileName) + '\s*$'))) {
            # WLAN AutoConfig uses its existing profile and retains the credential.
            & "$sys\netsh.exe" wlan connect "name=$($fields.ProfileName)" "interface=$($device[0].Name)" |
                Out-File -LiteralPath (Join-Path $run 'retry.txt')
            return
        }
    }
    'No previous connection profile was found on this interface.' | Out-File -LiteralPath (Join-Path $run 'retry.txt')
}
