/* SPDX-License-Identifier: ISC */
#include <ntddk.h>

/* Allocation hooks for the WDK WLAN TLV parser and generator. */
void *operator new(size_t size, ULONG_PTR context) noexcept
{
    UNREFERENCED_PARAMETER(context);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, size ? size : 1, 'tFcB');
}

void operator delete(void *buffer) noexcept
{
    if (buffer)
        ExFreePoolWithTag(buffer, 'tFcB');
}
