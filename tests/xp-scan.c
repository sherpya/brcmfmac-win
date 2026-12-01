/* SPDX-License-Identifier: ISC
 * On-device smoke test for the XP wireless OIDs. Access the BCM43143
 * through XP's NDISUIO protocol while Wireless Zero Configuration is stopped.
 * Only request a scan. Print counts without logging SSIDs or BSSIDs.
 */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0501
#endif
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <ntddndis.h>
#include <stddef.h>
#include <stdio.h>
#include <wchar.h>

#define BCM43143_ID L"USB\\VID_0A5C&PID_BD1E"
#define NDISUIO_IOCTL(fn) CTL_CODE(FILE_DEVICE_NETWORK, fn, METHOD_BUFFERED, FILE_READ_ACCESS | FILE_WRITE_ACCESS)
#define OPEN_ADAPTER NDISUIO_IOCTL(0x200)
#define QUERY_OID NDISUIO_IOCTL(0x201)
#define SET_OID NDISUIO_IOCTL(0x205)

struct oid_buffer {
    DWORD oid;
    DWORD data[16384];
};
static struct oid_buffer reply;

static BOOL services_ready(void)
{
    SC_HANDLE scm, service;
    SERVICE_STATUS state;
    BOOL ready = FALSE;

    scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) {
        fprintf(stderr, "Cannot open the service manager (error %lu).\n", GetLastError());
        return FALSE;
    }
    service = OpenServiceW(scm, L"WZCSVC", SERVICE_QUERY_STATUS);
    if (service) {
        if (!QueryServiceStatus(service, &state) || state.dwCurrentState != SERVICE_STOPPED) {
            fprintf(stderr, "Stop Wireless Zero Configuration before running this test (net stop WZCSVC).\n");
            CloseServiceHandle(service);
            goto done;
        }
        CloseServiceHandle(service);
    } else if (GetLastError() != ERROR_SERVICE_DOES_NOT_EXIST) {
        fprintf(stderr, "Cannot query Wireless Zero Configuration (error %lu).\n", GetLastError());
        goto done;
    }
    service = OpenServiceW(scm, L"Ndisuio", SERVICE_QUERY_STATUS);
    if (service) {
        ready = QueryServiceStatus(service, &state) && state.dwCurrentState == SERVICE_RUNNING;
        CloseServiceHandle(service);
    }
    if (!ready)
        fprintf(stderr, "The XP NDISUIO driver must be running (net start Ndisuio).\n");
done:
    CloseServiceHandle(scm);
    return ready;
}

static BOOL find_adapter(WCHAR name[128])
{
    HDEVINFO devices;
    SP_DEVINFO_DATA dev;
    WCHAR ids[512], guid[64];
    BOOL found = FALSE;

    devices = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE)
        return FALSE;
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &dev); ++i) {
        DWORD size, type;
        HKEY key;
        const WCHAR *id;
        if (!SetupDiGetDeviceRegistryPropertyW(devices, &dev, SPDRP_HARDWAREID, &type, (PBYTE)ids, sizeof(ids),
                                               &size) ||
            type != REG_MULTI_SZ || size < 2 * sizeof(WCHAR) || size % sizeof(WCHAR) || ids[size / sizeof(WCHAR) - 1] ||
            ids[size / sizeof(WCHAR) - 2])
            continue;
        id = ids;
        while (*id && _wcsicmp(id, BCM43143_ID))
            id += wcslen(id) + 1;
        if (!*id)
            continue;
        key = SetupDiOpenDevRegKey(devices, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_QUERY_VALUE);
        if (key == INVALID_HANDLE_VALUE)
            continue;
        size = sizeof(guid);
        if (RegQueryValueExW(key, L"NetCfgInstanceId", NULL, &type, (BYTE *)guid, &size) == ERROR_SUCCESS &&
            type == REG_SZ && size >= 2 && size < sizeof(guid) && guid[0] == L'{') {
            guid[size / sizeof(WCHAR)] = L'\0';
            wcscpy(name, L"\\DEVICE\\");
            wcscat(name, guid);
            found = TRUE;
        }
        RegCloseKey(key);
        if (found)
            break;
    }
    SetupDiDestroyDeviceInfoList(devices);
    return found;
}

static BOOL query_oid(HANDLE adapter, DWORD oid, DWORD *size)
{
    DWORD written;
    reply.oid = oid;
    if (!DeviceIoControl(adapter, QUERY_OID, &reply, 8, &reply, sizeof(reply), &written, NULL)) {
        fprintf(stderr, "Query of OID 0x%08lx failed (error %lu).\n", oid, GetLastError());
        return FALSE;
    }
    if (written < 8 || written > sizeof(reply)) {
        fprintf(stderr, "OID 0x%08lx returned an invalid buffer length.\n", oid);
        return FALSE;
    }
    *size = written - sizeof(reply.oid);
    return TRUE;
}

static BOOL count_networks(DWORD bytes)
{
    const BYTE *list = (const BYTE *)reply.data;
    const DWORD count = reply.data[0];
    const ULONG header = offsetof(NDIS_WLAN_BSSID_EX, IEs);
    ULONG offset = sizeof(DWORD), valid = 0, protected_count = 0, rsn_count = 0;
    for (; valid < count && offset <= bytes && bytes - offset >= header; ++valid) {
        const NDIS_WLAN_BSSID_EX *e = (const NDIS_WLAN_BSSID_EX *)(list + offset);
        ULONG ie = sizeof(NDIS_802_11_FIXED_IEs);
        BOOL rsn = FALSE;
        if (e->Length < header || e->Length > bytes - offset || (e->Length & 3) || e->IELength < ie ||
            e->IELength > e->Length - header || e->Ssid.SsidLength > 32 || e->Configuration.DSConfig < 2412000 ||
            e->Configuration.DSConfig > 2484000)
            break;
        while (e->IELength - ie >= 2 && e->IEs[ie + 1] <= e->IELength - ie - 2) {
            if (e->IEs[ie] == 48)
                rsn = TRUE;
            ie += 2U + e->IEs[ie + 1];
        }
        if (ie != e->IELength)
            break;
        protected_count += !!e->Privacy;
        rsn_count += rsn;
        offset += e->Length;
    }
    printf("BSSID entries %lu, valid %lu, protected %lu, with RSN %lu.\n", count, valid, protected_count, rsn_count);
    if (!count)
        fprintf(stderr, "No BSSIDs returned. Repeat within range of a 2.4 GHz access point.\n");
    return valid == count && offset == bytes && count > 0;
}

int main(void)
{
    WCHAR name[128];
    HANDLE adapter;
    DWORD scan[2] = {OID_802_11_BSSID_LIST_SCAN, 0}, bytes;
    BOOL ok = FALSE;

    if (!services_ready())
        return 1;
    if (!find_adapter(name)) {
        fprintf(stderr, "No installed BCM43143 USB network adapter found.\n");
        return 1;
    }
    adapter = CreateFileW(L"\\\\.\\Ndisuio", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (adapter == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Cannot open NDISUIO (error %lu). Run as an administrator.\n", GetLastError());
        return 1;
    }
    if (!DeviceIoControl(adapter, OPEN_ADAPTER, name, (DWORD)(wcslen(name) * sizeof(WCHAR)), NULL, 0, &bytes, NULL)) {
        fprintf(stderr, "Binding to BCM43143 failed (error %lu).\n", GetLastError());
        goto done;
    }
    if (!query_oid(adapter, OID_GEN_MEDIA_CONNECT_STATUS, &bytes))
        goto done;
    if (reply.data[0] != 1) { /* NdisMediaStateDisconnected */
        fprintf(stderr, "Disconnect the adapter before running this test.\n");
        goto done;
    }
    if (!DeviceIoControl(adapter, SET_OID, scan, sizeof(scan), NULL, 0, &bytes, NULL)) {
        fprintf(stderr, "Scan request failed (error %lu).\n", GetLastError());
        goto done;
    }
    puts("BCM43143 scan requested. Waiting eight seconds for results.");
    Sleep(8000);
    if (!query_oid(adapter, OID_802_11_BSSID_LIST, &bytes) || !count_networks(bytes) ||
        !query_oid(adapter, OID_GEN_MEDIA_CONNECT_STATUS, &bytes))
        goto done;
    if (reply.data[0] != 1) {
        fprintf(stderr, "Unexpected media state after scan (%lu).\n", reply.data[0]);
        goto done;
    }
    puts("Scan passed. The adapter remained disconnected.");
    ok = TRUE;
done:
    CloseHandle(adapter);
    return ok ? 0 : 1;
}
