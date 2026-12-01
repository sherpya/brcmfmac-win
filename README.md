# brcmfmac-win

A Windows XP NDIS 5.1 wireless miniport for the Broadcom BCM43143 USB FullMAC adapter. The INF matches `USB\VID_0A5C&PID_BD1E`. A cold adapter identifies itself as **Remote Download Wireless Adapter**. The PCIe and SDIO variants of the Linux driver use different transports and are outside the scope of this package.

The XP interface is designed for Wireless Zero Configuration in infrastructure mode on 2.4 GHz. It implements open networks and WPA2 with AES-CCMP. XP handles Personal or 802.1X authentication and the four-way handshake, then sends the resulting keys to the miniport. The driver implements network scans, link indications, signal and link-rate queries, and Ethernet packet delivery over USB. See **Validation** for the test coverage.

## Cross-build on Linux

Install GNU make 4.3 or later, MinGW-w64 GCC and binutils with the DDK headers, Python 3 and pefile. For example, on Debian:

```sh
sudo apt install make gcc-mingw-w64 binutils-mingw-w64 python3-pefile
make -j4 ARCH=all
```

| Target | Build command | Installation directory |
| --- | --- | --- |
| Windows XP SP3, 32-bit | `make` | `build/i386/package/` |
| Windows XP Professional x64 Edition SP2 | `make ARCH=amd64` | `build/amd64/package/` |

Copy the **entire** installation directory for the target machine. Alternatively, `make -j4 ARCH=all archive` creates `build/i386/brcmfmac-win-xp-i386.zip` and `build/amd64/brcmfmac-win-xp-amd64.zip`. Extract the matching ZIP before selecting the INF. The unstripped `brcmfmac.debug.sys` and its matching `brcmfmac.map` are one directory above the package. The build prepares compatibility headers inside its output directory and checks the PE architecture, native subsystem, checksum, relocation table, imports and firmware digest. Building from this tree works offline once the toolchain is installed.

To choose an output directory and repeat a build with a fixed PE timestamp:

```sh
make -j4 ARCH=all OUT=out SOURCE_DATE_EPOCH=1700000000
```

## Install on XP

1. Plug the dongle into the XP machine. For a VM, enable an EHCI or xHCI controller with a working guest driver and pass through the Broadcom adapter.
2. In **Device Manager**, open the device properties and check **Details → Hardware Ids** for `USB\VID_0A5C&PID_BD1E`.
3. In the Found New Hardware wizard, choose **Install from a list or specific location → Search for the best driver in these locations → Include this location in the search** and browse to the extracted directory for your architecture. Accept the unsigned driver prompt if XP displays it. If the device is already listed with an installation error, open **Device Manager → Update Driver** to run the wizard again.
4. Open **Network Connections → Wireless Network Connection → View Available Wireless Networks**. XP's Wireless Zero Configuration service (`WZCSVC`) must be running to use this UI.

The INF copies `brcmfmac43143.bin` to `%SystemRoot%\System32\drivers`. On initialization, the miniport selects the USB interface and reads the chip ID. For a cold BCM43143, it opens the firmware file in the kernel, validates its TRX header, length and CRC, and downloads it in acknowledged blocks to the dongle's RAM. It waits for the running firmware to answer before registering the wireless interface with XP. The file stays on disk for the next cold start. A warm adapter on the same supported USB ID can skip the download.

If installation fails, check `%SystemRoot%\setupapi.log` for the device ID and INF selection. For a device that reports Code 10, check **Event Viewer → System** for `brcmfmac`. The miniport records the initialization stage and NTSTATUS. Stage 1 covers USB configuration and firmware loading, stage 2 covers wireless firmware commands, stage 3 covers receive resources and stage 4 covers worker creation.

If XP sees a WPA2-Personal network but waits for network availability, check that its preferred profile uses **WPA2-PSK** and **AES**. Version 0.1.0.0 reported an empty PMKID cache, which caused XP SP3 to discard the WPA2 capabilities. After updating, select WPA2-PSK in the saved profile if it still shows WPA-PSK. To trace a connection, run `netsh ras set tracing * enabled` as administrator, reboot and reproduce once. Then run `netsh ras set tracing * disabled`. See `%windir%\Tracing\WZCTrace.log` for configuration and `EAPOL.log` in the same directory for authentication. DebugView with **Capture Kernel** enabled also shows the requested authentication mode, firmware association result and successful key installs under `brcmfmac:`.

## Validation

| Test | Result |
| --- | --- |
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

On the QEMU test host the dongle initially had no active USB configuration. QEMU acknowledged the guest's first SetConfiguration request, then the first firmware bulk write failed. Selecting USB configuration 1 on the host before passthrough allowed the guest download to complete. This detail applies to reproducing the QEMU test on an unconfigured Linux device.

## Sources and license

The boot protocol, BCDC control and data headers, firmware events, scan records and key formats follow Linux v6.12. The Windows miniport, USB IRPs and driver package are specific to this port. [Linux brcmfmac source](https://github.com/torvalds/linux/tree/v6.12/drivers/net/wireless/broadcom/brcm80211/brcmfmac)

The legacy NDIS/USB layout was compared with ages2001's RLTKLANT. The MinGW cross-build is based on work for AUDIONT and supports architecture and output directory selection, separate debug symbols and link maps, and reproducible timestamps. [RLTKLANT](https://github.com/ages2001/RLTKLANT) · [AUDIONT](https://github.com/ages2001/AUDIONT)

The driver source uses the ISC license. The 397312-byte firmware is included unmodified from linux-firmware release 20250211 under Broadcom's firmware agreement. The firmware notice, agreement and SHA-256 digest are in `packaging/firmware/`. [Driver license](LICENSE) · [Firmware provenance](packaging/firmware/BCM43143-NOTICE.txt) · [Firmware license](packaging/firmware/LICENCE.broadcom_bcm43xx)

## Windows 10 and Windows 11

The XP package uses the legacy 802.11-over-Ethernet interface, which Microsoft supported through Windows 7. A modern port needs a new Windows-facing driver layer and a WDK version compatible with its Visual Studio installation. WDI is an option for a Windows 10 target. WiFiCx is available starting with Windows 11. The BCM43143 boot protocol and firmware command handling are candidates for reuse. [NDIS compatibility](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/ndis-6-20-backward-compatibility) · [WDI design guide](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/wdi-miniport-driver-design-guide) · [WiFiCx overview](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/wifi-wdf-class-extension-wificx)
