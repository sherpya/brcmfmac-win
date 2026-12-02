/* SPDX-License-Identifier: ISC */
#include "scan.h"
#include "adapter.h"

/* A single PASSIVE_LEVEL caller owns bulk IN for the duration of this scan.
 * Bound each read so cancellation does not depend on firmware sending a final event. */
NTSTATUS brcm_scan_run(struct adapter *a, BOOLEAN passive,
                       const UCHAR *ssid, UCHAR ssid_length, volatile LONG *cancelled,
                       brcm_bss_visitor *visit, void *context)
{
    const ULONGLONG deadline = KeQueryInterruptTime() + 15ULL * 10000000;
    NTSTATUS status = brcm_wifi_scan(a->wifi, passive, ssid, ssid_length);
    if (!NT_SUCCESS(status))
        return status;
    for (;;) {
        int unused;
        if (InterlockedCompareExchange(cancelled, 0, 0)) {
            status = STATUS_CANCELLED;
            break;
        }
        if (KeQueryInterruptTime() >= deadline) {
            status = STATUS_IO_TIMEOUT;
            break;
        }
        status = brcm_poll(a, 250, 0, &unused);
        if (status == STATUS_IO_TIMEOUT)
            continue;
        if (!NT_SUCCESS(status))
            break;
        status = brcm_wifi_scan_status(a->wifi);
        if (status != STATUS_PENDING)
            break;
    }
    if (NT_SUCCESS(status))
        status = brcm_wifi_visit_bss(a->wifi, visit, context);
    else
        brcm_wifi_end_scan(a->wifi);
    return status;
}
