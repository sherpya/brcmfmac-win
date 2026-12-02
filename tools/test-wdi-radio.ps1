# SPDX-License-Identifier: ISC
#Requires -RunAsAdministrator
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Directory, [switch]$Panel)
$ErrorActionPreference = 'Stop'
$directoryPath = (Resolve-Path -LiteralPath $Directory).Path
$devices = @(Get-NetAdapter | Where-Object InterfaceDescription -like 'Broadcom BCM43143*brcmfmac WDI*')
if ($devices.Count -ne 1) { throw 'Expected one present BCM43143 WDI adapter.' }
$interfaceId = [guid]$devices[0].InterfaceGuid

if (!$Panel -and -not ('BrcmRadioProbe' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Threading;

public static class BrcmRadioProbe {
    const int RadioStateOpcode = 4;
    enum RadioState { Unknown, On, Off }
    [StructLayout(LayoutKind.Sequential)]
    struct PhyState {
        public uint Index;
        public RadioState Software;
        public RadioState Hardware;
    }

    [DllImport("wlanapi.dll")]
    static extern uint WlanOpenHandle(uint version, IntPtr reserved, out uint negotiated, out IntPtr client);
    [DllImport("wlanapi.dll")]
    static extern uint WlanCloseHandle(IntPtr client, IntPtr reserved);
    [DllImport("wlanapi.dll")]
    static extern uint WlanQueryInterface(IntPtr client, ref Guid id, int opcode, IntPtr reserved,
                                          out uint size, out IntPtr data, IntPtr valueType);
    [DllImport("wlanapi.dll")]
    static extern void WlanFreeMemory(IntPtr data);
    [DllImport("wlanapi.dll")]
    static extern uint WlanSetInterface(IntPtr client, ref Guid id, int opcode, uint size,
                                        ref PhyState data, IntPtr reserved);
    [DllImport("wlanapi.dll")]
    static extern uint WlanScan(IntPtr client, ref Guid id, IntPtr ssid, IntPtr ies, IntPtr reserved);

    static readonly int PhyBytes = Marshal.SizeOf(typeof(PhyState));
    static void Check(uint code, string operation) {
        if (code != 0)
            throw new Win32Exception((int)code, operation + " failed, Win32=" + code);
    }

    static PhyState Query(IntPtr client, Guid id, string when, Action<string> log) {
        uint bytes;
        IntPtr data;
        Check(WlanQueryInterface(client, ref id, RadioStateOpcode, IntPtr.Zero,
                                 out bytes, out data, IntPtr.Zero), "WlanQueryInterface");
        try {
            // This miniport advertises exactly one PHY.
            if (data == IntPtr.Zero || bytes < 4 + PhyBytes || Marshal.ReadInt32(data) != 1)
                throw new InvalidOperationException("Expected radio state for one BCM43143 PHY.");
            PhyState phy = (PhyState)Marshal.PtrToStructure(IntPtr.Add(data, 4), typeof(PhyState));
            log(when + " PHY=" + phy.Index + " hardware=" + phy.Hardware + " software=" + phy.Software);
            return phy;
        } finally { WlanFreeMemory(data); }
    }

    public static void Run(Guid id, Action<string> log) {
        IntPtr client;
        uint version;
        Check(WlanOpenHandle(2, IntPtr.Zero, out version, out client), "WlanOpenHandle");
        try {
            PhyState phy = Query(client, id, "Before", log);
            phy.Software = RadioState.On;
            uint result = WlanSetInterface(client, ref id, RadioStateOpcode, (uint)PhyBytes, ref phy, IntPtr.Zero);
            log("WlanSetInterface(On) Win32=" + result);
            Thread.Sleep(1500);
            Query(client, id, "After ON", log);
            result = WlanScan(client, ref id, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
            log("WlanScan request Win32=" + result);
            Thread.Sleep(17000);
            Query(client, id, "After scan wait", log);
        } finally { WlanCloseHandle(client, IntPtr.Zero); }
    }
}
'@
}

$prefix = if ($Panel) { 'brcm-panel-' } else { 'brcm-radio-on-' }
$name = $prefix + (Get-Date -Format 'yyyyMMdd-HHmmss-fff')
$run = New-Item -ItemType Directory -Path (Join-Path $env:TEMP $name)
$etl = Join-Path $run.FullName "$name.etl"
$report = Join-Path $run.FullName "$name.txt"
$providers = Join-Path $run.FullName 'providers.txt'
@('{4c6069f2-924e-419a-88ee-b5f0c3e76569} 0xffffffffffffffff 5', # brcmfmac WDI
  '{9580d7dd-0379-4658-9870-d5be7d52d6de} 0xffffffffffffffff 5', # WLAN AutoConfig
  '{92061e3d-21cd-45bc-a3df-0e8ae5e8580a} 0xffffffffffffffff 5') | Set-Content -Encoding Ascii $providers
$logman = Join-Path $env:SystemRoot 'System32\logman.exe'
& $logman start $name -ets -o $etl -pf $providers -f bincirc -max 16
if ($LASTEXITCODE) { throw 'Could not start the radio trace.' }
try {
    $log = [Action[string]]{ param($line)
        $entry = (Get-Date -Format 'HH:mm:ss.fff') + ' ' + $line
        Add-Content -LiteralPath $report -Value $entry
        Write-Host $entry
    }
    if ($Panel) {
        $nic = $devices[0]
        $os = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'
        $log.Invoke("Windows build $($os.CurrentBuildNumber).$($os.UBR), driver $($nic.DriverVersion)")
        [void](Read-Host 'Switch Wi-Fi off in the Windows panel, wait five seconds, then press Enter here')
        $log.Invoke('Wi-Fi off step completed')
        [void](Read-Host 'Switch Wi-Fi on, open the network list and try your WPA2 network if visible. Press Enter here when done')
        $current = Get-NetAdapter | Where-Object InterfaceGuid -eq $nic.InterfaceGuid
        $problem = Get-PnpDeviceProperty -InstanceId $nic.PnPDeviceID -KeyName DEVPKEY_Device_ProblemCode -ErrorAction SilentlyContinue
        $leases = @()
        if ($current) {
            $leases = @(Get-NetIPAddress -InterfaceIndex $current.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
                Where-Object { $_.PrefixOrigin -eq 'Dhcp' -and $_.AddressState -eq 'Preferred' })
        }
        $log.Invoke("Adapter status=$($current.Status), PnP problem=$($problem.Data), preferred IPv4 DHCP leases=$($leases.Count)")
    } else {
        [BrcmRadioProbe]::Run($interfaceId, $log)
    }
} catch {
    $_.Exception.ToString() | Add-Content -LiteralPath $report
    throw
} finally {
    & $logman stop $name -ets
    if ($LASTEXITCODE) { Write-Warning "Could not stop the trace. Local files: $($run.FullName)" }
    else {
        Copy-Item -LiteralPath $report,$etl -Destination $directoryPath -ErrorAction Stop
        Write-Host "Saved $name.txt and $name.etl in $directoryPath"
    }
}
