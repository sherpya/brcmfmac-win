# brcmfmac-win

Wireless drivers for the Broadcom BCM43143 USB FullMAC adapter (`USB\VID_0A5C&PID_BD1E`). A cold adapter identifies itself as **Remote Download Wireless Adapter**. Windows 2000 and XP share an x86 miniport. XP x64 uses an NDIS 5.1 miniport, and the x64 WDI miniport has been tested on Windows 10 22H2 and Windows 11 build 26300.10075. [Windows 2000 installation](#windows-2000-professional-sp4-x86) · [XP installation](#install-on-xp) · [Windows 10 and 11 installation](#windows-10-and-windows-11)

The XP interface is designed for Wireless Zero Configuration in infrastructure mode on 2.4 GHz. It implements open networks and WPA2 with AES-CCMP. XP handles Personal or 802.1X authentication and the four-way handshake, then sends the resulting keys to the miniport. The driver implements network scans, link indications, signal and link-rate queries, and Ethernet packet delivery over USB. See **Validation** for the test coverage.

## Cross-build the Windows 2000 and XP driver on Linux

Install GNU make 4.3 or later, MinGW-w64 GCC and binutils with the DDK headers, Python 3 and pefile. For example, on Debian:

```sh
sudo apt install make gcc-mingw-w64 binutils-mingw-w64 python3-pefile
make -j4 ARCH=all archive
```

| Target | Build command | Installation directory |
| --- | --- | --- |
| Windows 2000 SP4 x86, XP SP3 x86 and XP x64 SP2 | `make ARCH=all` | `build/package/` |
| Windows 2000 SP4 and XP SP3, 32-bit | `make` | `build/i386/package/` |
| Windows XP Professional x64 Edition SP2 | `make ARCH=amd64` | `build/amd64/package/` |

Extract **`build/brcmfmac-win-2000-xp.zip`** and select `brcmfmac.inf` on any of the three systems.
The INF installs `brcmfmac.sys` on x86 or `brcmfmac64.sys` on XP x64. Both use the service name
`brcmfmac` and the same firmware file. XP x64 registers NDIS 5.1 only.

The archive target also produces a ZIP under each architecture's build directory. Each contains the files and INF
models for that architecture. The corresponding `brcmfmac.debug.sys` and `brcmfmac.map` stay under `build/i386/`
or `build/amd64/`. The build checks the PE architecture, native subsystem, checksum, relocations, imports and
firmware digest. It works offline once the toolchain is installed.

To choose an output directory and repeat a build with a fixed PE timestamp:

```sh
make -j4 ARCH=all OUT=out SOURCE_DATE_EPOCH=1700000000
```

## Windows 2000 Professional SP4 x86

Select the extracted INF in Device Manager with the BCM43143 passed through to the guest.
To include the standalone disconnected scan probe, build with `make -j4 TARGET_OS=win2k ARCH=i386 archive`
and extract `build/win2k/i386/brcmfmac-win-win2k-i386.zip`. Each x86 build checks imports against the
symbols verified in the Windows 2000 SP4 x86 kernel, HAL, NDIS and USB libraries.

Starting with 0.1.2.2, either x86 package installs on both Windows 2000 SP4 and XP SP3.
Both contain the same `brcmfmac.sys` and `brcmfmac.inf`. Windows 2000 uses `[Devices]` and XP uses
`[Devices.NTx86.5.1]` to select the same installation section.
The miniport requests NDIS 5.1 first and retries once with NDIS 5.0 if NDIS rejects the version or characteristics.
With kernel debug output enabled during driver load, look for `brcmfmac: registered NDIS 5.0 miniport` on
Windows 2000 SP4 and `brcmfmac: registered NDIS 5.1 miniport` on XP SP3.

**Keep the Windows Wireless Configuration service (`WZCSVC`) stopped while using `wzc2k`.**
The wzc2k installer stops and disables it system-wide. This also disables native wired 802.1X
authentication. Uninstalling wzc2k restores the previous startup type and running state.

For a standalone scan test, use an administrator command prompt, stop `WZCSVC` if it is
running, start Ndisuio, and run `win2k-scan.exe` from the extracted folder.
If you stopped `WZCSVC` manually for this test, return it to its previous state afterward.
Record its BSSID and RSN counts, unplug and reinsert the dongle, and repeat.
On a Windows 2000 SP4 x86 guest, the probe returned seven valid protected BSSIDs
with RSN information and the BCM43143 stayed disconnected. On the same guest,
`wzc2k list` (0.1.0.2) reported the adapter as idle and `wzc2k scan` returned
nine BSSIDs advertising WPA2-PSK/CCMP. With the wzc2k 0.1.0.3 service, the guest
authenticated, obtained a DHCP lease and completed the project's LAN speed test
with its virtual Ethernet disconnected. One run measured 5.24 Mbit/s download
and 2.36 Mbit/s upload. After a later reattachment, wzc2k 0.1.0.4 found the
adapter but reported `Saved profile: no` and stayed idle. The Linux host's
NetworkManager journal identified both profile MAC addresses as scan addresses it
had assigned to the dongle. After a physical unplug, Linux read a globally
administered permanent address from the freshly started adapter.
With scan MAC randomization disabled for the dongle and the profile saved under
that address, the tester reported automatic WPA2 reconnection after a guest reboot
and after detaching and reattaching the USB device in VirtualBox.

## Install on XP

1. Plug the dongle into the XP machine. For a VM, enable an EHCI or xHCI controller with a working guest driver and pass through the Broadcom adapter.
2. In **Device Manager**, open the device properties and check **Details → Hardware Ids** for `USB\VID_0A5C&PID_BD1E`.
3. In the Found New Hardware wizard, choose **Install from a list or specific location → Search for the best driver in these locations → Include this location in the search** and browse to the extracted directory for your architecture. Accept the unsigned driver prompt if XP displays it. If the device is already listed with an installation error, open **Device Manager → Update Driver** to run the wizard again.
4. Open **Network Connections → Wireless Network Connection → View Available Wireless Networks**. XP's Wireless Zero Configuration service (`WZCSVC`) must be running to use this UI.

The INF copies `brcmfmac43143.bin` to `%SystemRoot%\System32\drivers`. On initialization, the miniport selects the USB interface and reads the chip ID. For a cold BCM43143, it opens the firmware file in the kernel, validates its TRX header, length and CRC, and downloads it in acknowledged blocks to the dongle's RAM. It waits for the running firmware to answer before registering the wireless interface with XP. The file stays on disk for the next cold start. A warm adapter on the same supported USB ID can skip the download.

If installation fails, check `%SystemRoot%\setupapi.log` for the device ID and INF selection. For a device that reports Code 10, check **Event Viewer → System** for `brcmfmac`. The miniport records the initialization stage and NTSTATUS. Stage 1 covers USB configuration and firmware loading, stage 2 covers wireless firmware commands, stage 3 covers receive resources and stage 4 covers worker creation.

If XP sees a WPA2-Personal network but waits for network availability, check that its preferred profile uses **WPA2-PSK** and **AES**. Version 0.1.0.0 reported an empty PMKID cache, which caused XP SP3 to discard the WPA2 capabilities. After updating, select WPA2-PSK in the saved profile if it still shows WPA-PSK. To trace a connection, run `netsh ras set tracing * enabled` as administrator, reboot and reproduce once. Then run `netsh ras set tracing * disabled`. See `%windir%\Tracing\WZCTrace.log` for configuration and `EAPOL.log` in the same directory for authentication. DebugView with **Capture Kernel** enabled also shows the requested authentication mode, firmware association result and successful key installs under `brcmfmac:`.

## Validation

XP version 0.1.1.1 retries station startup once when the firmware reports a recoverable
radio-off state. A bulk OUT timeout after firmware startup triggers one endpoint reset per
outage. A successful subsequent write rearms recovery. NDIS packet and error counters
remain available while the USB worker is busy.

| Test | Result |
| --- | --- |
| Cold start with the combined 0.1.2.2 package | The same ZIP and INF worked on Windows 2000 SP4 x86, XP SP3 x86 and XP Professional x64 SP2. The tester physically unplugged the BCM43143 between guest tests. The Linux host had no BCM43143 firmware installed, so each guest loaded the firmware from the package. |
| Connection and recovery on XP x86 and x64 with 0.1.1.1 | The tester exercised the physical dongle on both architectures, including idle periods, guest restarts, disabling and enabling the adapter, and hot removal and reinsertion. After reinsertion, XP installed the driver again and prompted for the Wi-Fi passphrase. |
| Cold start in XP SP3 x86, physical BCM43143 through QEMU EHCI | Windows installed the INF, transferred 397312 firmware bytes in 265 USB writes, received the postboot response and reported Device Manager problem code 0. |
| Network discovery in XP SP3 x86 | A scan through the XP NDIS interface returned 14 valid BSS records, including 13 with RSN information. The adapter remained disconnected. |
| Reinstall, surprise removal and warm replug in XP SP3 x86 | Reinstall completed without a reboot. The removed adapter disappeared from Device Manager. On the new virtual USB port XP prompted for the unsigned driver again. The device kept its USB ID, answered with postboot ID `0xa123`, skipped the download and returned eight valid BSS records on a second scan. |
| XP SP3 x86 WPA2 capability detection | With the NDIS query supplied from each packaged SYS, the emulated XP SP3 WZC capability parser returned error 13 for 0.1.0.0 and success for 0.1.1.0. It recognized open, WPA2-802.1X/AES and WPA2-PSK/AES. |
| WPA2-Personal on XP SP3 x86 with the physical BCM43143 | With version 0.1.1.0, the tester reported a successful connection to a WPA2-Personal access point and a successful ping to Google in VirtualBox. Protocol replay also covers pairwise and group CCMP keys, replay-counter conversion and error paths. DHCP was not independently checked. |
| Single-stream LAN throughput on XP SP3 x86 | The tester measured 17.59 Mbit/s download and 10.13 Mbit/s upload in one run with version 0.1.1.0. The USB adapter used 2.4 GHz and the Linux test server used 5 GHz on the same WLAN. |
| First installation on XP Professional x64 Edition SP2 | With a clean snapshot, the Found New Hardware wizard found version 0.1.1.0 in the specified folder, selected the Net class, and completed installation of the physical BCM43143 on VirtualBox EHCI. An earlier installation path failed with error 87 when `NetCfgx.dll` received an unrecognized setup class during `DIF_INSTALLDEVICE`. |
| Single-stream LAN throughput on XP Professional x64 Edition SP2 | The tester measured 4.48 Mbit/s download and 3.45 Mbit/s upload with VirtualBox EHCI. On the same VM with the emulated Intel xHCI controller (`8086:1e31`) and xHCI98 3.6.0.0, the tester measured 16.49 Mbit/s download and 10.99 Mbit/s upload. Both configurations used brcmfmac-win 0.1.1.0 and connected the dongle at USB High-Speed. |

Run `make ARCH=amd64 test-wifi` on a Linux host with Wine to replay firmware control replies and receive frames against the production Wi-Fi code. Tests exercise capability discovery, PMKID list replacement, cached 802.1X and Personal association requests, scan conversion, request identifiers, malformed input, association information and reset handling.

For a hardware regression test, `make ARCH=all xp-scan` produces `xp-scan.exe` under each architecture's build directory. On a disconnected XP test machine, open an administrator command prompt, run `net stop WZCSVC`, `net start Ndisuio`, then `xp-scan.exe`. The console reports the number of valid network records and verifies that the adapter stayed disconnected. Run `net start WZCSVC` to restore Wireless Zero Configuration afterward.

To measure single-stream LAN throughput, run `python3 tools/xp-speedtest.py --bind <host-LAN-IP>` on Linux. Open the printed HTTP address in the XP browser and select **Start test**. Route traffic through the USB adapter. The page measures download and upload separately in Mbit/s. A wired Linux endpoint avoids sharing Wi-Fi airtime with XP. The XP tray displays the transmit link rate reported by the firmware.

The same page completed both transfers in Internet Explorer 5 on a Windows 2000 Mini 311.
Restart the Python server after editing the HTML. It loads the page at startup.

On the QEMU test host the dongle initially had no active USB configuration. QEMU acknowledged the guest's first SetConfiguration request, then the first firmware bulk write failed. Selecting USB configuration 1 on the host before passthrough allowed the guest download to complete. This detail applies to reproducing the QEMU test on an unconfigured Linux device.

## Sources and license

The boot protocol, BCDC control and data headers, firmware events, scan records and key formats follow Linux v6.12. The Windows miniport, USB IRPs and driver package are specific to this port. [Linux brcmfmac source](https://github.com/torvalds/linux/tree/v6.12/drivers/net/wireless/broadcom/brcm80211/brcmfmac)

The legacy NDIS/USB layout was compared with ages2001's RLTKLANT. The MinGW cross-build is based on work for AUDIONT and supports architecture and output directory selection, separate debug symbols and link maps, and reproducible timestamps. [RLTKLANT](https://github.com/ages2001/RLTKLANT) · [AUDIONT](https://github.com/ages2001/AUDIONT)

The driver source uses the ISC license. The 397312-byte firmware is included unmodified from linux-firmware release 20250211 under Broadcom's firmware agreement. The firmware notice, agreement and SHA-256 digest are in `packaging/firmware/`. [Driver license](LICENSE) · [Firmware provenance](packaging/firmware/BCM43143-NOTICE.txt) · [Firmware license](packaging/firmware/LICENCE.broadcom_bcm43xx)

Each distribution includes a single `LICENSES.txt` with the driver license, firmware notice and full Broadcom agreement. This file stays in the distribution directory. Include it when redistributing the driver and firmware, including copies exported from the Windows Driver Store.

## Windows 10 and Windows 11

Build and test-sign the WDI driver once, then use the same package on both x64 test guests. The hardware results below identify the driver and OS builds used for each test.

The WDI scan worker uses the same firmware scan deadline as the Windows 2000/XP miniport.
Run `make ARCH=amd64 test-wifi` to exercise the WDI worker with a simulated adapter and USB input.
The replay covers successful completion, a quiet receive queue, a late completion, task cancellation
and adapter loss. The WDK build and guest tests below exercise the Windows WDI integration.

### Create a test certificate and sign the driver

On the build machine, install Visual Studio with **Desktop development with C++** and matching Windows SDK and WDK builds. The tested toolchain uses VS 2026 and SDK/WDK build 28000 (kit directory `10.0.28000.0`). Open **Developer PowerShell for Visual Studio** in the repository root. [Microsoft WDK installation](https://learn.microsoft.com/en-us/windows-hardware/drivers/download-the-wdk)

Create a code-signing certificate once under your build account. Its private key stays in that account's certificate store. [New-SelfSignedCertificate](https://learn.microsoft.com/en-us/powershell/module/pki/new-selfsignedcertificate)

```powershell
$certOptions = @{
    Type              = 'CodeSigningCert'
    Subject           = 'CN=brcmfmac-win WDI Test'
    CertStoreLocation = 'Cert:\CurrentUser\My'
    KeyExportPolicy   = 'NonExportable'
    HashAlgorithm     = 'SHA256'
}
$cert = New-SelfSignedCertificate @certOptions
$cert.Thumbprint
```

In the same shell, pass the certificate thumbprint to MSBuild. For later builds, you can select the same certificate again with `$cert = Get-Item "Cert:\CurrentUser\My\<thumbprint>"`, replacing `<thumbprint>` with the value printed above.

```powershell
msbuild wdi\brcmfmac.proj /p:Platform=x64 "/p:CertificateThumbprint=$($cert.Thumbprint)"
```

The project builds the SYS and PDB, validates the INF with InfVerif, signs the SYS, generates the catalog with Inf2Cat and signs the catalog. For a kit installed outside the default location, add `"/p:KitRoot=..."` pointing to the directory containing `Include`, `Lib`, `bin` and `tools`.

Use the directory printed after **Signed package** in the build output (`build\wdi\package-*`). Copy that entire directory to each guest. It contains the SYS, INF, CAT, firmware, `LICENSES.txt` and `brcmfmac-test.cer`, the public certificate used to verify this build. The matching PDB stays alongside the package directory on the build machine. The test guests only need Windows' built-in installation tools.

### Prepare the test VM

1. Shut down the dedicated test VM and take a snapshot. Enable a USB controller (xHCI was tested) and pass the dongle through to the guest. In Device Manager, check **Properties → Details → Hardware Ids** for `USB\VID_0A5C&PID_BD1E`.
2. Record the Windows build (`winver`), Secure Boot state (`msinfo32`) and Memory Integrity setting (**Windows Security → Device security → Core isolation**). The Windows 10 run used Memory Integrity off. Leave the guest's current Memory Integrity setting in place for the first Windows 11 test. The SYS and catalog both carry a test signature.
3. Open **PowerShell as administrator** in the guest and run the following command. If Secure Boot policy blocks the change, check that you have the guest's BitLocker recovery key if encryption is enabled, then disable Secure Boot in the **test VM's** firmware settings and retry. Restart the guest after the command succeeds. [Microsoft test-signing procedure](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/the-testsigning-boot-configuration-option)

   ```powershell
   bcdedit /set testsigning on
   ```

### Install the test-signed package

After the guest reboots, open an elevated PowerShell. Confirm that the current boot entry shows `testsigning Yes`, then change to the package directory copied from the build machine.

```powershell
bcdedit /enum '{current}'
$pkg = Read-Host 'Full path to the copied package directory'
Set-Location -LiteralPath $pkg
```

Trust the package's public certificate in the guest, check both signatures, then install the INF with the dongle attached. Windows stages the firmware alongside the driver in the Driver Store. Save the **Published Name** (`oemNN.inf`) printed by PnPUtil for removal. [Test certificate installation](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/installing-a-test-certificate-on-a-test-computer) · [PnPUtil commands](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax)

```powershell
$cert = Import-Certificate -FilePath .\brcmfmac-test.cer -CertStoreLocation Cert:\LocalMachine\Root
Import-Certificate -FilePath .\brcmfmac-test.cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null
foreach ($file in '.\brcmfmacwdi.sys', '.\brcmfmac.cat') {
    $sig = Get-AuthenticodeSignature -LiteralPath $file
    if ($sig.Status -ne 'Valid' -or $sig.SignerCertificate.Thumbprint -ne $cert.Thumbprint) {
        throw "Signature verification failed for $file"
    }
}
Start-Service WlanSvc
pnputil /add-driver .\brcmfmac.inf /install
```

### Verify the dongle

Run these commands before connecting. Expect PnP problem code **0**, a driver version matching `DriverVer` in the package INF, and the known 2.4 GHz access point in the scan with its BSSID, channel and authentication type. On Windows 11, if Windows requests location access to list BSSIDs, review **Settings → Privacy & security → Location** in the test guest. [Windows WLAN location access](https://learn.microsoft.com/en-us/windows/win32/nativewifi/wi-fi-access-location-changes)

```powershell
$nic = Get-NetAdapter | Where-Object PnPDeviceID -like 'USB\VID_0A5C&PID_BD1E\*'
Get-PnpDeviceProperty -InstanceId $nic.PnPDeviceID -KeyName DEVPKEY_Device_ProblemCode | Select-Object Data
Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -eq $nic.PnPDeviceID | Select-Object InfName, DriverVersion
netsh wlan show networks mode=bssid "interface=$($nic.Name)"
```

Select the Broadcom interface in the Windows Wi-Fi menu and connect to a **2.4 GHz WPA2-Personal/AES** network. Enter the passphrase in the Windows dialog. A cold replug can create a second interface with a separate profile list. Select the current Broadcom interface and save the profile there if Windows asks again.

```powershell
netsh wlan show interfaces
$ip = Get-NetIPAddress -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 |
    Where-Object { $_.PrefixOrigin -eq 'Dhcp' -and $_.AddressState -eq 'Preferred' }
$gateway = (Get-NetIPConfiguration -InterfaceIndex $nic.ifIndex).IPv4DefaultGateway.NextHop
$ip | Select-Object InterfaceAlias, IPAddress, PrefixOrigin
ping.exe -4 -n 4 -S $ip.IPAddress $gateway
```

Confirm WPA2-Personal and CCMP in the interface output, a preferred DHCP lease, and replies from the gateway. The source-bound ping lets the VM keep Ethernet connected. If installation fails, check `%windir%\inf\setupapi.dev.log` for the USB ID and **Event Viewer → Applications and Services Logs → Microsoft → Windows → CodeIntegrity → Operational** for signature or image-load errors.

### Restore the test guest

Restore the pre-test snapshot, or unplug the dongle and use an elevated PowerShell. Replace `oemNN.inf` with the published name recorded for this driver. If the certificate was added solely for this test, run the certificate commands from the copied package directory. If the guest was already in test mode for another driver, preserve its original setting.

```powershell
pnputil /delete-driver oemNN.inf /uninstall
$testCert = Get-PfxCertificate -FilePath .\brcmfmac-test.cer
certutil -delstore TrustedPublisher $testCert.Thumbprint
certutil -delstore Root $testCert.Thumbprint
bcdedit /set testsigning off
```

Restart the guest for the boot change to take effect. Restore any VM firmware settings changed for the test.

### Windows 10 hardware results

On Windows 10 Pro 22H2 x64 build 19045.7846 with VirtualBox xHCI, the initial probe (0.2.0.0)
downloaded 397,312 bytes in 265 acknowledged writes and received postboot ID `0xa123`.
It found 14 BSSIDs, including 13 with RSN information. On warm attachment the firmware
returned the same postboot ID with zero download writes.

Windows started driver 0.2.1.2 and listed 13 networks through `netsh wlan show networks mode=bssid`
while the station was disconnected. Version 0.2.2.0 also started and listed 18 networks.
It adds host-directed association, CCMP key installation, Ethernet/802.11 conversion and EAPOL
transmission with per-frame firmware status. On 0.2.2.5 Windows rejected an intentionally wrong
passphrase, then connected to the same channel-1 AP with WPA2-Personal/AES-CCMP and a valid
credential. Both EAPOL replies received successful firmware TX statuses before the two
successful ADD_CIPHER_KEYS commands. The Broadcom interface obtained a preferred IPv4 DHCP
lease. Source-bound pings reached both its gateway and the LAN server.

On 0.2.3.1 the dongle transferred 28 MiB down at 21.08 Mbit/s and 36 MiB up at
28.35 Mbit/s in repeated 4 MiB requests. Both the gateway and the LAN server answered
four of four pings. A longer repeat ended with 2,359,296 bytes missing from one download.
Sustained download reliability is still under investigation. After physical removal under
traffic the same package started on cold attachment with PnP problem code 0. It listed
24 networks, including the test SSID. Windows assigned the cold USB serial a separate
WLAN interface with its own profile list.

### Windows 11 hardware results

On a Windows 11 x64 VirtualBox guest (build 26300.10075), updating a powered BCM43143 from 0.2.3.4 to 0.2.3.5
recovered the same USB device instance from Device Manager Code 10. The running firmware
returned `0xa123` with zero download writes. It initially rejected the station start with
`BCME_RADIOOFF` and radio disable mask `0x5` (software radio off and MPC power saving).
The recovery completed, PnP reported problem code 0, and a successful scan populated the
Windows Wi-Fi network list.

With the guest's Ethernet disconnected, the Windows Wi-Fi switch turned the radio off and
back on. Three scans then completed successfully. WLAN AutoConfig confirmed WPA2-Personal
with AES-CCMP, both key installations succeeded, and the Broadcom interface had a preferred
IPv4 DHCP lease with PnP problem code 0. The tester reported a successful Internet ping,
followed by loss of connectivity before starting the LAN speed test. Before the disconnect,
WDI logged command and task timeouts for `WDI_TASK_SCAN` (event 5002). Ten subsequent WLAN
scan requests failed with `0xc0000001` and the network list stayed empty. The USB device
was still present with PnP problem code 0 at both ends of that capture. The cause of the
initial timeout and sustained download and upload performance remain under investigation.

On the same guest, a cold start with 0.2.3.6 loaded 397,312 firmware bytes, completed a scan
and connected to the AP. During that connection, 80 consecutive USB bulk OUT transfers ended
in cancellation, while bulk IN continued receiving packets. WDI then logged command and
task timeouts for `WDI_TASK_DISCONNECT`. About 159 seconds after the first timed-out
write, the Linux host logged a USB reset and enumerated the device again. The dongle
disappeared from the guest. The cause of the initial USB timeout remains open.

A second run with 0.2.3.6 on this guest stayed connected throughout a six-minute
observation window. Both the gateway and the LAN server answered two pings each,
and an HTTP download bound to the BCM43143 returned all 1,024 requested bytes.
The USB timeout did not recur in this run.

After updating to 0.2.3.7, the tester completed three consecutive LAN speed tests
on the BCM43143 with the guest Ethernet disconnected. The Wi-Fi connection stayed up.

| Run | Download (Mbit/s) | Upload (Mbit/s) |
| --- | ---: | ---: |
| 1 | 24.14 | 36.11 |
| 2 | 16 | 37.8 |
| 3 | 15.7 | 40.32 |

The update log records device driver version 0.2.3.7 and PnPUtil exit code 3010
(restart required). The USB trace covers the update. Whether the driver invoked
endpoint recovery during these transfers remains unknown.

### Hardware test tools

With the repository on the guest, set `$pkg` to the full path of the signed package directory. Run this command from the repository root in an elevated PowerShell to install it and record a hardware run.

```powershell
.\tools\test-wdi.ps1 -Package $pkg
```

Each run writes the PnP and WLAN output, ETL and decoded events under `build/wdi/run-*`. Raw captures and transcripts can identify the machine and nearby networks. Keep them local and redact identifiers from excerpts before sharing.
Inspect `FirmwareReady` for the boot result and `Command` for WDI completion status.
For USB write timeouts, `TxPipeRecovery` records the endpoint reset result
(`EndpointReset`) and the first subsequent successful write (`WriteResumed`).
To capture a disconnect on a test network, run
`tools\trace-wdi-link.ps1 -Directory <directory> -Server <LAN-IPv4> -Port <port> -Reconnect`.
The script records up to six minutes after connection and checks the gateway and LAN server
through the adapter when it still has a preferred DHCP address.
The `TxStatusCapability` event records the original and negotiated firmware `tlv` masks and the
result of restoring the original setting. The `Frame` event records the
outcome of individual EAPOL sends. `ConnectRequest` records connection parameters without
including passwords, keys or frame bodies.
To capture a connection attempt, create an empty directory and run
`tools\trace-wdi-connection.ps1 -Directory <directory>` from an elevated PowerShell. Connect
using Windows, then run the same command with `-Stop`. The optional `-RetryLastProfile` switch
asks WLAN AutoConfig to use the last profile on the Broadcom interface. Windows must already
have saved that profile. This Windows 10 VirtualBox guest exposes no sleep or hibernate state
according to `powercfg /a`.
After connecting, `tools\test-wdi-link.ps1` checks the IPv4 DHCP address and gateway route, then
pings the gateway. Pass `-Server <LAN-IPv4>` to also measure download and upload against
`tools/xp-speedtest.py` on a LAN host. The script records results in `build/wdi/link-*` and
checks the selected interface before transmitting.
With Ethernet connected, use `-BindToDongle` to validate the source-specific route and bind
the test traffic to the station's DHCP address. The transfer check also verifies the local
address reported by curl. For a sustained test, specify `-TransferBytes 4194304 -DurationSeconds 30`.
The duration applies to each direction. The client checks the byte count for every request.
The [hardware acceptance matrix](PORTING.md#hardware-acceptance-tests) applies to both Windows versions.
