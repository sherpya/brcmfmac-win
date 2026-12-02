/* SPDX-License-Identifier: ISC
 * Copyright (c) 2010-2012 Broadcom Corporation
 * BCM43143 firmware ABI from Linux v6.12 brcmfmac bcdc.c, fweh.h,
 * fwil.h, fwil_types.h and brcmu_wifi.h. Integers are little-endian
 * except the fields inside a Broadcom Ethernet event envelope. */
#ifndef BRCMF_FWPROTO_H
#define BRCMF_FWPROTO_H

enum brcm_cmd {
    BRCMF_C_UP = 2,
    BRCMF_C_DOWN = 3,
    BRCMF_C_SET_PROMISC = 10,
    BRCMF_C_GET_RATE = 12,
    BRCMF_C_SET_INFRA = 20,
    BRCMF_C_SET_AUTH = 22,
    BRCMF_C_GET_BSSID = 23,
    BRCMF_C_GET_SSID = 25,
    BRCMF_C_SET_SSID = 26,
    BRCMF_C_GET_CHANNEL = 29,
    BRCMF_C_GET_RADIO = 37,
    BRCMF_C_SET_RADIO = 38,
    BRCMF_C_DISASSOC = 52,
    BRCMF_C_GET_BCNPRD = 75,
    BRCMF_C_SET_WEP_RESTRICT = 82,
    BRCMF_C_SET_PM = 86,
    BRCMF_C_GET_CURR_RATESET = 114,
    BRCMF_C_GET_RSSI = 127,
    BRCMF_C_GET_VALID_CHANNELS = 217,
    BRCMF_C_GET_VAR = 262,
    BRCMF_C_SET_VAR = 263
};

#define BRCMF_RADIO_SW_DISABLE 1UL
#define BRCMF_RADIO_MPC_DISABLE 4UL
#define BRCMF_BCME_RADIOOFF (-9)

enum brcm_event {
    BRCMF_E_SET_SSID = 0,
    BRCMF_E_DEAUTH = 5,
    BRCMF_E_DEAUTH_IND = 6,
    BRCMF_E_DISASSOC_IND = 12,
    BRCMF_E_LINK = 16,
    BRCMF_E_ESCAN_RESULT = 69
};

struct brcm_bcdc {
    ULONG cmd, length, flags, status;
    UCHAR payload[8192];
};

struct brcm_ssid {
    ULONG length;
    UCHAR bytes[32];
};

struct brcm_escan_request {
    ULONG version;
    USHORT action, sync_id;
    struct brcm_ssid ssid;
    UCHAR bssid[6], bss_type, scan_type;
    LONG probes, active_time, passive_time, home_time;
    ULONG channel_count;
};

struct brcm_bss {
    ULONG version, length;
    UCHAR bssid[6];
    USHORT beacon_period, capability;
    UCHAR ssid_len, ssid[32];
    ULONG rate_count;
    UCHAR rates[16];
    USHORT chanspec, atim_window;
    UCHAR dtim_period;
    SHORT rssi;
    CHAR phy_noise;
    UCHAR n_cap;
    ULONG nbss_cap;
    UCHAR ctl_ch;
    ULONG reserved32;
    UCHAR flags, reserved[3], basic_mcs[16];
    USHORT ie_offset;
    ULONG ie_length;
    SHORT snr;
};

struct brcm_wsec_key {
    ULONG index, length;
    UCHAR data[32];
    ULONG pad1[18], algorithm, flags, pad2[3], iv_initialized, pad3;
    ULONG rx_iv_high;
    USHORT rx_iv_low;
    ULONG pad4[2];
    UCHAR peer[6];
};

/* BCM43143 uses the original brcmf_pmk_list_le format for pmkid_info. */
#define BRCMF_MAX_PMKIDS 16
struct brcm_pmkid {
    UCHAR bssid[6], pmkid[16];
};
struct brcm_pmk_list {
    ULONG count;
    struct brcm_pmkid entries[BRCMF_MAX_PMKIDS];
};
C_ASSERT(sizeof(struct brcm_pmkid) == 22);
C_ASSERT(sizeof(struct brcm_ssid) == 36);
C_ASSERT(sizeof(struct brcm_pmk_list) == 356);

C_ASSERT(sizeof(struct brcm_escan_request) == 72);
C_ASSERT(FIELD_OFFSET(struct brcm_bss, ie_length) == 120);
C_ASSERT(sizeof(struct brcm_wsec_key) == 164);
C_ASSERT(FIELD_OFFSET(struct brcm_wsec_key, peer) == 156);

#endif
