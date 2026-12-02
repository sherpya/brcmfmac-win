/* SPDX-License-Identifier: ISC */
#pragma once
#include "../src/wifi.h"

struct adapter;
NTSTATUS brcm_scan_run(struct adapter *a, BOOLEAN passive,
                       const UCHAR *ssid, UCHAR ssid_length, volatile LONG *cancelled,
                       brcm_bss_visitor *visit, void *context);
