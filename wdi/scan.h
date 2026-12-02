/* SPDX-License-Identifier: ISC */
#pragma once
#include "../src/wifi.h"

struct command;
NTSTATUS brcm_scan_run(struct command *c, BOOLEAN passive, const UCHAR *ssid, UCHAR ssid_length,
                       brcm_bss_visitor *visit);
