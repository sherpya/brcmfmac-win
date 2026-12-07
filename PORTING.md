# brcmfmac-win porting report

Research date: 2026-12-02. Project baseline: `566cdb7`, driver 0.1.1.0.
Device: Broadcom BCM43143 USB FullMAC, `USB\VID_0A5C&PID_BD1E`, 2.4 GHz infrastructure mode.

**Windows 2000 SP4 x86 is the closest port to the working XP driver.** Windows 98 SE and Me can use the same
firmware protocol, but need their own installation and kernel compatibility work. For Windows 10, start from
Microsoft's WDI miniport. For Windows 11, start from the KMDF WiFiCx sample. On the modern systems the first
hardware question is whether the information and frames available over Broadcom USB meet the Windows WLAN contract.
The dongle has passed WPA2-Personal and LAN traffic tests on Windows 2000 SP4 x86 and XP. [Windows 2000 results](README.md#windows-2000-professional-sp4-x86) · [XP validation](README.md#validation) ·
[Microsoft NDIS versions][ndis] · [WDI design guide][wdi] · [WiFiCx overview][wificx]

| Target | Driver and connection manager | First useful result |
| --- | --- | --- |
| Windows 98 original, x86 | NDIS 4.1. Odyssey documents this OS. A separate driver feasibility study is needed. | Establish which miniport and USB APIs the original release provides. |
| Windows 98 SE and Me, x86 | NDIS 5.0 with a Win9x WDM/USB miniport and an external Wi-Fi client. | Cold-boot the dongle, then return a real scan to Odyssey. Test each OS separately. |
| Windows 2000 SP4, x86 | NDIS 5.0 miniport and the separate wzc2k connection manager. | wzc2k 0.1.0.3 authenticated using WPA2-PSK/CCMP and obtained a DHCP lease. A LAN speed test over the dongle measured 5.24 Mbit/s down and 2.36 Mbit/s up. |
| Windows XP SP3 x86 and XP x64 SP2 | Existing NDIS 5.1 miniport with Wireless Zero Configuration. | Reference systems for association, key installation and real traffic. |
| Windows 10 x64 | WDI lower-edge miniport with the Windows WLAN service. | Have Windows discover the physical adapter and display real scan results. |
| Windows 11 x64 | KMDF + WiFiCx for Wi-Fi control, NetAdapterCx for packet queues. | Replace the sample's simulated scan and carry real traffic over USB. |

## What the XP implementation establishes

The cold dongle enumerates as *Remote Download Wireless Adapter*. The driver selects the USB interface, validates a
TRX image and downloads it into RAM. One recorded cold start transferred 397,312 bytes in 265 USB writes. On a
warm replug the same USB device ID returned the firmware's internal postboot ID `0xa123`. Logging both values
distinguishes Windows enumeration from a successful firmware start. Linux also lists an SDIO BCM43143, with a
different device ID and transport. A Microsoft Update Catalog search for the exact **USB** ID returned no matches
on the research date. An SDIO package chosen by chip name would exercise a different driver.
[XP validation](README.md#validation) · [Linux supported devices][chips] · [Linux USB boot code][linux-usb] ·
[Exact USB ID in Microsoft Update Catalog][catalog]

| Project source | What transfers to another port |
| --- | --- |
| [Firmware ABI](src/fwproto.h) and [Wi-Fi implementation](src/wifi.c) | BCDC control messages, scan records, firmware events, association IEs, key layout and replay counters. Several structures embed legacy NDIS types. Preserve the wire sizes, offsets and endianness when changing the OS-facing types. |
| [USB transport](src/usb.c) | USB descriptors, boot requests, TRX validation, acknowledged writes and the cold/warm decision. File access, cancellation, buffer lifetime and power handling depend on the target OS. |
| [XP miniport](src/miniport.c) | Reference for OID results, media indications and ordering EAPOL sends with key changes. It registers NDIS 5.1, selects `NdisMedium802_3` and passes Ethernet frames over BCDC. |
| [Protocol replay](tests/wifi-replay.c) and [scan probe](tests/xp-scan.c) | Replay tests cover scan, association, keys and error paths. The live scan probe opens XP's NDISUIO device. Reuse its expected results with a transport available on the target. |

XP x86 connected to a WPA2-Personal AP and passed IP traffic. The recorded single-stream LAN measurements were
17.59/10.13 Mbit/s down/up on x86, 4.48/3.45 on x64 with VirtualBox EHCI, and 16.49/10.99 on the same x64 VM
with xHCI98. Both x64 configurations reported USB High-Speed. Keep the guest controller, its driver and the LAN
endpoint constant for comparisons. The XP record contains no independent DHCP check or hardware WPA2-Enterprise
test. [Test conditions and results](README.md#validation) · [xHCI98][xhci]

### Firmware, upstream source and licensing

Use the unmodified `brcm/brcmfmac43143.bin` from linux-firmware release 20250211, commit
`5bc5868b7ee5a243abdd73cfcd3bbf7166f4f42f`. The checked-in binary's SHA-256 was verified for this report:
`a0ace23094652c3aa3bcd480906b1a769d0169afcc3b5f074b187a30d8617e03`. Ship the Broadcom agreement and notice
alongside the image for this device. The project's **ISC** license covers its driver source. External projects
have their own terms, including GPL-2.0-or-later for `usb-wdm-free`. The proprietary supplicants below are
interoperability references. [Project license](LICENSE) · [Firmware notice](packaging/firmware/BCM43143-NOTICE.txt) ·
[Broadcom agreement](packaging/firmware/LICENCE.broadcom_bcm43xx) · [Pinned firmware][firmware] ·
[Linux v6.12 brcmfmac sources][linux] · [usb-wdm-free][usb-wdm]

## Windows 2000 SP4

The x86 target and disconnected scan probe are available via
`make TARGET_OS=win2k archive`. Starting with 0.1.2.2 the x86 miniport is shared
with XP and negotiates NDIS 5.1 or 5.0 at load time. The combined package passed cold-start tests on
Windows 2000 SP4 x86, XP SP3 x86 and XP x64 SP2. Its INF selects a separate NDIS 5.1 image on XP x64.
Each x86 import is checked against the SP4 export baseline. The independent wzc2k package
uses a user-mode LiberNT RSNA supplicant and a native NDIS 5.0 protocol to carry
EAPOL frames and key OIDs. [Build and VM smoke test](README.md#windows-2000-professional-sp4-x86)

**Keep `WZCSVC` stopped while wzc2k manages the adapter.** Windows 2000 SP4's
Wireless Configuration service supplies the Microsoft 802.1X client for both wired
and wireless networks. The wzc2k installer disables the service machine-wide and
restores its original startup type and running state on uninstall. [Microsoft KB 313664][win2k-8021x]

1. **Test x86 registration and removal.** Both systems use the same PE 5.0 image and INF. Windows 2000
   uses the undecorated Models section and XP selects `Devices.NTx86.5.1`. Both point to `Adapter.NT`.
   Verify NDIS 5.0 registration on SP4 and 5.1 on XP SP3. Test unplug during
   traffic on both systems. On 2000 the USB receive worker detects removal and the miniport registers shutdown
   separately for each adapter. XP supplies cancel-send, PnP notification and shutdown callbacks through NDIS 5.1.
   [Makefile](Makefile) · [XP PE checker](tools/check-driver.py) · [Microsoft INF rules][inf-models] ·
   [Working Windows 2000 USB Ethernet INF][inf-2000]
2. **Bring up USB and scan before starting a supplicant.** Microsoft describes a WDM lower edge under an NDIS
   miniport for USB network devices. Compare its device-object and IRP lifetime with ages2001's RLTKLANT native
   USB path. Use AUDIONT for MinGW build conventions and USBNT as a host-controller reference where relevant.
   For the first scan, issue `OID_802_11_BSSID_LIST_SCAN`, read `OID_802_11_BSSID_LIST` and verify the AP's
   BSSID, channel and RSN information element. [Microsoft KB 224784][wdm-miniport] · [RLTKLANT][rltklant] ·
   [AUDIONT][audiont] · [USBNT][usbnt] · [Project scan probe](tests/xp-scan.c)
3. **Prove WPA2-Personal/AES with one connection manager active.** Capture the advertised authentication/cipher
   pair, association result, EAPOL delivery and successful pairwise and group key installs. XP previously
   discarded valid WPA2 capabilities when the driver's reported PMKID cache capacity was zero. Keep that case in
   the 2000 tests. Microsoft's historical 802.1X update documents enterprise authentication and WEP-era keying.
   The external clients below explicitly document the PSK/AES mode needed for a home AP.
   [XP failure and fix](README.md#install-on-xp) · [Microsoft KB 313664][win2k-8021x] · [wpa_supplicant Windows notes][wpa]

## Windows 98, 98 SE and Me

**Start with 98 SE.** First-edition 98 uses NDIS 4.1. SE and Me use NDIS 5.0. In `usb-wdm-free`, the Win9x
Realtek USB Ethernet INF uses `$Chicago$`, `DevLoader=*ndis` and `DeviceVxDs` to load a WDM miniport through
NDIS.VXD. Its separate 2000 INF uses the NT installation path. The author also records a real RTL8157 test under
98 SE. This gives us a practical precedent for network binding, USB and removal on Win9x. The Broadcom command
set and Wi-Fi authentication still come from our driver and supplicant. [NDIS version table][ndis] ·
[98 SE/Me example INF][inf-98] · [2000 example INF][inf-2000] · [Real USB hardware test][rtl-test]

Validate how the miniport opens the firmware file on a clean Win9x installation. XP hard-codes
`\SystemRoot\System32\drivers\brcmfmac43143.bin` and imports `ZwCreateFile`, `ZwQueryInformationFile` and
`ZwReadFile`. Choose a 9x destination and matching file-access API together. Compare the actual guest exports
for events, waits, threads and USB requests with the miniport's import table. Verify cold boot, warm replug and
unplug during a scan on each guest. Install and verify the guest USB **host controller** before testing the
dongle. xHCI98 is a reference for an emulated xHCI controller. [Firmware loader](src/usb.c) ·
[Realtek source and import lists][rtl-src] · [xHCI98][xhci]

### Supplicants worth testing

| Client | Evidence from the authors or vendor | Use with this project |
| --- | --- | --- |
| **wpa_supplicant**, historical Windows NDIS/WinPcap backend, open source | Upstream reported operation on 2000, with most testing on XP. The Windows README lists WPA2-PSK/CCMP. [Upstream README in Debian][wpa] · [Historical FreeBSD source import][wpa-bsd] | First open candidate on 2000. Check adapter enumeration, OID access and EAPOL delivery separately. WinPcap 3.1 was its project's last stable 9x release. This establishes packet-driver availability, while the supplicant build still needs a 9x test. [WinPcap OS matrix][winpcap] |
| **WIRE1x**, open source | The authors document releases for 98/Me/2000 and describe adapter selection, NDIS OIDs, RSN processing and CCMP. [Original paper][wire-2004] · [Adapter-control paper][wire-ndis] | Useful source for driving 9x adapters. The papers alone do not establish an end-to-end WPA2-Personal connection on 98 with the BCM43143. |
| **Funk Odyssey Client**, proprietary | The November 2004 guide lists 98, 98 SE, Me, 2000 and XP, requires Microsoft 802.11 OIDs, and describes WPA2 with a passphrase and AES. It identifies an EXE installer for 98. [Funk user and administrator guide][odyssey] · [Funk data sheet][odyssey-ds] | Best single reference across XP, 2000 and 98 SE. First capture a successful connection on XP with Odyssey, then compare the same AP, client generation and OID sequence on the older guest. |
| **Cisco Secure Services Client 5.1**, proprietary | Cisco lists Windows 2000 SP4 x86 and documents WPA2 Personal with AES. [Supported systems][cisco-os] · [Documented association modes][cisco-wpa] | Second independent client on 2000 if one client sees the AP but fails to associate or install keys. Cisco's 5.1 platform list does not include 98/Me. |

The Funk guide is a vendor manual hosted on an archive that can block automated downloads. Its original CD
filename is `OdysseyClientAdmin.pdf`. The linked Funk data sheet is a directly accessible PDF.
Juniper's later data sheet also lists 98, Me and 2000 for the standard edition and limits the FIPS edition
to XP and 2000. The Juniper mirror returned HTTP 500 on a direct check. For a 98 test, look for the standard
edition and its Win9x installer.
[Funk guide][odyssey] · [Funk data sheet][odyssey-ds] · [Juniper edition comparison][odyssey-editions]

## Windows 10 and 11

Microsoft ended support after Windows 7 for wireless miniports that emulate Ethernet. Its statement that earlier
*Native WLAN* drivers can work on Windows 10 concerns a different interface from the one implemented here.
Changing the XP INF or signing the XP x64 binary cannot supply the modern WLAN interface.
[NDIS compatibility boundary][compat] · [WDI design guide][wdi]

### Windows 10 x64 with WDI

Use the Microsoft WDI sample to implement the vendor lower edge. Windows supplies the upper edge and WLAN
connection manager. WDI is in maintenance mode. A reasonable first Windows 10 target for this project is 22H2
x64. A WDI build can also be evaluated on the intended Windows 11 build if a single package is desirable.
Record that result per OS build before claiming support. [WDI design and lifecycle][wdi] · [Microsoft WDI sample][wdi-sample]

The main feasibility test is **frame format**. The XP code exchanges Ethernet payloads inside Broadcom BCDC.
WDI passes 802.11 frames in `NET_BUFFER_LIST` chains and describes special header handling for EAPOL.
Compare actual send/receive headers, address fields, priority and encryption metadata in both directions. For
control, map the firmware's scan records, association result, request/response IEs, key installation and link
events to WDI tasks and indications. Exercise cancellation and a second connect after failure. Record any
required information the firmware cannot supply before committing to the full implementation.
[WDI data path][wdi-data] · [Transmit operations][wdi-tx] · [Scan task][wdi-scan] ·
[Connect task][wdi-connect] · [Association result fields][wdi-assoc] · [Broadcom implementation](src/wifi.c)

### Windows 11 x64 with WiFiCx

Use Microsoft's **kernel-mode** WiFiCx sample. It has a buildable solution, hard-coded scan/association data,
an emulated link between two adapters, and a documented open-network test. Build that sample first to verify the
toolchain and Windows WLAN UI. Then replace its scan data with a live firmware scan and its emulated link with
USB-backed NetAdapterCx queues. Wire up device start/stop, power transitions, task completion and peer/queue
lifetime. Verify WPA2 with the Windows supplicant by observing EAPOL and cipher-key commands on real hardware.
WiFiCx starts with Windows 11. Choose the minimum supported class-extension version explicitly and guard newer
APIs when supporting multiple Windows 11 releases. [WiFiCx architecture][wificx] ·
[Microsoft sample and source][wificx-sample] · [Writing the client driver][wificx-client] ·
[Version targeting][wificx-versions] · [Cipher-key command][cx-keys]

### WDK build, firmware packaging and diagnosis

- **Toolchain.** Use the Windows 11 VM with Visual Studio Community. Microsoft's download page lists VS 2026
  with WDK 28000.3231, and WDK 26100.6584 for VS 2022, as of the research date. Check the installed VS major
  version, select Desktop development with C++ and the WDK component, and pair the SDK and WDK **build numbers**.
  The EWDK is a self-contained alternative. Keep matching PDBs for the test SYS. The existing MinGW build and
  `SOURCE_DATE_EPOCH` remain useful for the XP baseline. [WDK and EWDK installation][wdk] · [XP build](Makefile)
- **Firmware package.** For Windows 10 22H2 and Windows 11, package the firmware alongside the modern driver
  in the Driver Store using DIRID 13. Resolve the driver's image directory at runtime, then open the packaged
  file and use the existing TRX checks and RAM download protocol. The driver-store guidance describes
  `IoGetDriverDirectory` with `DriverDirectoryImage`. Include the firmware in the driver catalog, ship
  `LICENSES.txt` in the distribution directory and test cold attachment after a complete power loss. [Driver Store file access][store] ·
  [Package isolation][isolation] · [Microsoft USB driver samples][usb-samples]
- **Installation and signing.** Validate the INF with InfVerif, generate the target catalog with Inf2Cat and
  test-sign the package for a dedicated guest. Install using `pnputil /add-driver brcmfmac.inf /install`.
  Record Secure Boot and Memory Integrity settings. For ordinary public distribution, plan for Microsoft
  signing and HLK/WHCP. Microsoft's attestation route is for testing and does not qualify a driver for retail
  Windows Update. [InfVerif][infverif] · [Inf2Cat][inf2cat] · [PnPUtil][pnputil] ·
  [Test-signing policy][testsign] · [Release signing][signing] · [Dashboard options][dashboard]
- **Diagnostics.** Use `%windir%\inf\setupapi.dev.log` for install and binding. Use
  `netsh wlan show drivers`, `netsh wlan show interfaces` and `netsh wlan show networks mode=bssid` to check
  what Windows sees. For an association failure, capture `netsh trace start scenario=wlan tracefile=wlan.etl`,
  reproduce once, then run `netsh trace stop`. Record firmware status, task ID, disconnect reason and key
  operation status without logging key bytes. Run WinDbg/KDNET over a separate supported adapter so debugging
  survives a dongle reset. [SetupAPI device log][setup-log] · [netsh wlan][netsh] · [WLAN tracing][etw] · [KDNET][kdnet]

## Hardware acceptance tests

On Windows 10 build 19045.7846, driver 0.2.2.3 associated with the selected channel-1 AP.
The firmware supplied the real 99-byte association request and 180-byte response.
The WDI client received three EAPOL frames and submitted three EAPOL replies during a deliberately
incorrect-PSK run. Each transmit timed out waiting for a matching firmware TXSTATUS. The driver's
`Frame` event had EtherType `0x888e`, tags `0x09000001` to `0x09000003` and result `-1` for
those sends. Windows logged WLAN-AutoConfig event 11006 with reason `0x48005`. This prompted a
check of the packet tag and radio outcome required when WDI sets
`bTxCompleteRequired`. USB completion establishes transfer to the dongle only. The firmware's
`tlv` iovar accepted the signalling flags and returned them on readback. A follow-up capture
on 0.2.2.4 resolved the mismatch. Three 147-byte USB transfers completed successfully and
the dongle returned TXSTATUS type 4 with words `1`, `2`, and `3`. These echo the slot and
sequence. The firmware clears the host FIFO bits in the returned status. Build 0.2.2.5
matches those two identifiers and decodes the status independently of the FIFO. Windows
set `bTxCompleteRequired=0` on these specific EAPOL replies. [Frame replay with the observed TXSTATUS](tests/wdi-frame.c)

On 0.2.2.5 the negative test finished without installing keys. The next attempt with the
valid credential completed on the same adapter. The AP associated on channel 1, the firmware
acknowledged both EAPOL replies, and both WDI add-key requests completed successfully.
WLAN-AutoConfig event 8001 recorded WPA2-Personal/AES-CCMP, and the dongle acquired a
preferred IPv4 DHCP lease.
A preferred Ethernet route to the gateway was still present during this connection check.

With the test sockets bound to the BCM43143 DHCP address, build 0.2.3.1 reached the
gateway and LAN server (4/4 replies each). Repeated 4 MiB HTTP requests yielded
21.08 Mbit/s down and 28.35 Mbit/s up over 28 MiB and 36 MiB, respectively.
The server saw the Wi-Fi source address. A subsequent 30-second-per-direction run
failed in download after receiving 1,835,008 of 4,194,304 bytes in one request.
A separate socket probe reproduced a stalled download with an open TCP receive window.
The cause remains undetermined.

Physical removal during LAN traffic disconnected the warm interface. The cold
USB instance started on the same driver (PnP event 410,
problem code 0). Windows enumerated the station under a different WLAN interface GUID,
which had no profile for the test AP. A subsequent scan listed 24 networks, including
the test SSID. The Windows 2000 SP4 guest also assigned a different interface GUID
when the dongle was passed through again after reboot. wzc2k 0.1.0.3 consequently
found no profile under the new GUID. Version 0.1.0.4 keys its profile by the BCM43143
firmware MAC. On the Linux test host, NetworkManager logged both MAC addresses
seen by wzc2k as addresses it had assigned during scans. The miniport reads
`cur_etheraddr` at startup, so a warm handoff can carry the host's scan address
into the guest. Power-cycling the dongle restored its globally administered address.
With that address stable and the profile saved, the Windows 2000 tester reported
automatic reconnection after reboot and USB reattachment with wzc2k 0.1.0.4.
XP's Wireless Zero Configuration and modern WLAN AutoConfig manage
their own profiles. On Windows 10/11, compare the USB instance ID, interface GUID
and MAC before and after a replug. The matching device installation entry in
`%SystemRoot%\inf\setupapi.dev.log` records which driver package Windows selected.
[WLAN profiles by interface](https://learn.microsoft.com/en-us/windows/win32/api/wlanapi/nf-wlanapi-wlangetprofilelist) ·
[Device installation log](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/setupapi-logging--windows-vista-and-later-)

A stable per-device USB serial lets Windows recognize the device after a port
change. For fixed installations, FTDI documents how to use a port-based identity.
`IgnoreHWSerNum` makes matching devices on the same port share an instance.
The Broadcom vendor package still needs a comparison on this device. A firmware download can also change the descriptors at
re-enumeration, as in Infineon's two-stage FX3 boot process.
[Windows USB identity](https://devblogs.microsoft.com/oldnewthing/20041110-00/?p=37343) ·
[FTDI AN_107, §7.1](https://ftdichip.com/wp-content/uploads/2020/08/AN_107_AdvancedDriverOptions_AN_000073.pdf#page=25) ·
[Windows USB settings](https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-device-specific-registry-settings) ·
[Infineon AN76405, §4.2.3](https://www.infineon.com/assets/row/public/documents/30/42/infineon-an76405--ez-usb-fx3fx3s-boot-options-applicationnotes-en.pdf#page=10)

The Windows 10 VM does not expose a sleep state. On Windows 11 build
26300.10075 the WDI driver subsequently passed the radio switch, WPA2-Personal and DHCP tests.
The tester subsequently completed three consecutive LAN download and upload tests after
updating to 0.2.3.7. The per-run rates and USB trace coverage are recorded in the
[Windows 11 hardware results](README.md#windows-11-hardware-results).

Use the same physical dongle and a known 2.4 GHz WPA2-Personal/AES AP. The rows below are proposed tests for
each new target. Record the OS build, USB controller and driver version, firmware digest and client version
with each run. Keep the XP hardware results as the comparison point. [Existing validation](README.md#validation)

| Test | Evidence to keep |
| --- | --- |
| Cold install and warm replug | Matched USB ID, firmware bytes acknowledged, postboot response, interface registration, and result on replug. |
| Scan while disconnected | Observed BSSID, channel and RSN IE. The list comes from the radio and the adapter stays disconnected. |
| WPA2-Personal connection | Association status, EAPOL exchange, pairwise and group key completion, DHCP lease and a gateway ping routed through the dongle. |
| Recovery | Wrong passphrase followed by a correct one, disconnect/reconnect, unplug during I/O and suspend/resume. Record whether each pending request completes and whether key state is cleared. |
| Traffic | Single-stream LAN download/upload, preferably against a wired endpoint. Record actual throughput separately from the firmware-reported link rate. [Local speed test](tools/xp-speedtest.py) |

[ndis]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/overview-of-ndis-versions
[chips]: https://wireless.docs.kernel.org/en/latest/en/users/drivers/brcm80211.html
[linux]: https://github.com/torvalds/linux/tree/v6.12/drivers/net/wireless/broadcom/brcm80211/brcmfmac
[linux-usb]: https://github.com/torvalds/linux/blob/v6.12/drivers/net/wireless/broadcom/brcm80211/brcmfmac/usb.c
[catalog]: https://www.catalog.update.microsoft.com/Search.aspx?q=USB%5CVID_0A5C%26PID_BD1E
[firmware]: https://gitlab.com/kernel-firmware/linux-firmware/-/blob/5bc5868b7ee5a243abdd73cfcd3bbf7166f4f42f/brcm/brcmfmac43143.bin
[xhci]: https://github.com/yeokm1/xhci98
[inf-models]: https://learn.microsoft.com/en-us/windows-hardware/drivers/install/inf-manufacturer-section
[wdm-miniport]: https://ftp.zx.net.nz/pub/archive/ftp.microsoft.com/MISC/KB/en-us/224/784.HTM
[rltklant]: https://github.com/ages2001/RLTKLANT
[audiont]: https://github.com/ages2001/AUDIONT
[usbnt]: https://github.com/ages2001/USBNT
[usb-wdm]: https://github.com/yeokm1/usb-wdm-free
[rtl-src]: https://github.com/yeokm1/usb-wdm-free/tree/main/src/net/rtl815x
[inf-98]: https://github.com/yeokm1/usb-wdm-free/blob/main/src/net/rtl815x/RTL81598.INF
[inf-2000]: https://github.com/yeokm1/usb-wdm-free/blob/main/src/net/rtl815x/RTL815X.INF
[rtl-test]: https://github.com/yeokm1/usb-wdm-free/blob/main/docs/testing/2026-11-07-rtl8157-hardware.md
[win2k-8021x]: https://ftp.zx.net.nz/pub/archive/ftp.microsoft.com/MISC/KB/en-us/313/664.HTM
[wpa]: https://sources.debian.org/src/wpasupplicant/0.6.10-2.1/wpa_supplicant/README-Windows.txt/
[wpa-bsd]: https://cgit.freebsd.org/src/diff/wpa_supplicant/README-Windows.txt?id=b2cbddbd4361766d55c5f9dae81f71f44577bb6a
[winpcap]: https://www.winpcap.org/misc/faq.htm
[wire-2004]: https://wire.cs.nycu.edu.tw/wire1x/WIRE1x_2004.pdf
[wire-ndis]: https://wire.cs.nycu.edu.tw/wire1x/WIRE1x_NDIS.pdf
[odyssey]: https://www.manualzz.com/doc/37269389/funk-software-odyssey-client-user-and-administrator-guide
[odyssey-ds]: https://www.gammasolutions.com/wp-content/uploads/pdf/Odyssey_spec_web.pdf
[odyssey-editions]: https://www.etruserve.com.tw/juniper/data/ds_Odyssey%20Client.pdf
[cisco-os]: https://www.cisco.com/en/US/docs/wireless/wlan_adapter/secure_client/5.1.0/administration/guide/C3_DeploySSC.html
[cisco-wpa]: https://www.cisco.com/en/US/docs/wireless/wlan_adapter/secure_client/5.1.0/administration/guide/C5_Troubleshooting.html
[compat]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/ndis-6-20-backward-compatibility
[wdi]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/wdi-miniport-driver-design-guide
[wdi-data]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/wdi-general-datapath-interfaces
[wdi-tx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/wdi-transmit-operations-and-offloads
[wdi-sample]: https://github.com/microsoft/Windows-driver-samples/tree/main/network/wlan/WDI
[wdi-scan]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/oid-wdi-task-scan
[wdi-connect]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/oid-wdi-task-connect
[wdi-assoc]: https://learn.microsoft.com/en-us/windows-hardware/drivers/network/wdi-tlv-association-result
[wificx]: https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wifi-wdf-class-extension-wificx
[wificx-sample]: https://github.com/microsoft/Windows-driver-samples/tree/main/network/wlan/wificx
[wificx-client]: https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/writing-a-wificx-client-driver
[wificx-versions]: https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/building-a-wificx-driver-for-multiple-versions-of-windows
[cx-keys]: https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/oid-wdi-set-add-cipher-keys
[wdk]: https://learn.microsoft.com/en-us/windows-hardware/drivers/download-the-wdk
[store]: https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/run-from-driver-store
[isolation]: https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/driver-isolation
[usb-samples]: https://learn.microsoft.com/en-us/windows-hardware/drivers/usbcon/usb-driver-samples-in-wdk
[infverif]: https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/infverif
[inf2cat]: https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/inf2cat
[pnputil]: https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax
[testsign]: https://learn.microsoft.com/en-us/windows-hardware/drivers/install/the-testsigning-boot-configuration-option
[signing]: https://learn.microsoft.com/en-us/windows-hardware/drivers/install/kernel-mode-code-signing-policy--windows-vista-and-later-
[dashboard]: https://learn.microsoft.com/en-us/windows-hardware/drivers/dashboard/driver-signing-offerings
[setup-log]: https://learn.microsoft.com/en-us/windows-hardware/drivers/install/setupapi-device-installation-log-entries
[netsh]: https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/netsh-wlan
[etw]: https://learn.microsoft.com/en-us/windows/win32/ndf/troubleshooting-wireless-lan-connections
[kdnet]: https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/setting-up-a-network-debugging-connection
