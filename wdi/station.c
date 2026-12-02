/* SPDX-License-Identifier: ISC */
#include "adapter.h"
#include "frame.h"

static NDIS_STATUS association(struct command *c, WDI_CONNECT_BSS_ENTRY_CONTAINER *candidate,
                               BOOLEAN secure, NTSTATUS result)
{
    WDI_INDICATION_ASSOCIATION_RESULT_LIST list = {0};
    WDI_ASSOCIATION_RESULT_CONTAINER bss = {0};
    WDI_ASSOCIATION_RESULT_PARAMETERS_CONTAINER *p = &bss.AssociationResultParameters;
    WDI_PHY_TYPE phy = WDI_PHY_TYPE_ERP;
    UCHAR *out;
    ULONG size;
    NDIS_STATUS rc;
    struct brcm_assoc_frames *frames = NULL;
    bss.BSSID = candidate->BSSID;
    p->AssociationStatus = result == STATUS_SUCCESS ? WDI_ASSOC_STATUS_SUCCESS :
        result == STATUS_CANCELLED ? WDI_ASSOC_STATUS_ABORTED : WDI_ASSOC_STATUS_FAILURE;
    p->IHVAssociationStatus = (ULONG)result;
    p->BandID = WDI_BAND_ID_2400;
    p->DSInfo = WDI_DS_UNKNOWN;
    p->AuthAlgorithm = secure ? WDI_AUTH_ALGO_RSNA_PSK : WDI_AUTH_ALGO_80211_OPEN;
    p->MulticastDataCipherAlgorithm = p->UnicastCipherAlgorithm = secure ? WDI_CIPHER_ALGO_CCMP : WDI_CIPHER_ALGO_NONE;
    p->MulticastMgmtCipherAlgorithm = WDI_CIPHER_ALGO_NONE;
    p->PortAuthorized = result == STATUS_SUCCESS && !secure;
    bss.ActivePhyTypeList.ElementCount = 1;
    bss.ActivePhyTypeList.pElements = &phy;
    if (candidate->Optional.BeaconFrame_IsPresent || candidate->Optional.ProbeResponseFrame_IsPresent) {
        bss.Optional.BeaconProbeResponse_IsPresent = TRUE;
        bss.BeaconProbeResponse = candidate->Optional.BeaconFrame_IsPresent ? candidate->BeaconFrame : candidate->ProbeResponseFrame;
    }
    list.AssociationResults.ElementCount = 1;
    list.AssociationResults.pElements = &bss;
    if (result == STATUS_SUCCESS) {
        frames = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*frames), 'fFcB');
        if (!frames) return NDIS_STATUS_RESOURCES;
        {
            NTSTATUS capture = brcm_wifi_assoc_frames(c->adapter->wifi, frames);
            brcm_trace_assoc_frames(frames, capture);
            if (NT_SUCCESS(capture)) {
                p->ReAssociation = frames->reassoc;
                p->WMMQoSEnabled = frames->wmm;
                bss.Optional.AssociationRequestFrame_IsPresent = TRUE;
                bss.AssociationRequestFrame.pElements = frames->request;
                bss.AssociationRequestFrame.ElementCount = frames->req_bytes;
                bss.Optional.AssociationResponseFrame_IsPresent = TRUE;
                bss.AssociationResponseFrame.pElements = frames->response;
                bss.AssociationResponseFrame.ElementCount = frames->resp_bytes;
            }
        }
    }
    rc = GenerateWdiIndicationAssociationResultFromIhv(&list, sizeof(WDI_MESSAGE_HEADER), &c->adapter->tlv, &size, &out);
    if (frames) ExFreePoolWithTag(frames, 'fFcB');
    if (rc == NDIS_STATUS_SUCCESS) {
        brcm_indicate(c, WDI_INDICATION_ASSOCIATION_RESULT, rc, TRUE, out, size);
        FreeGenerated(out);
    }
    return rc;
}

void brcm_station_down(struct adapter *a, WDI_ASSOC_STATUS reason)
{
    struct command c = {0};
    WDI_INDICATION_DISASSOCIATION_PARAMETERS p = {0};
    ULONG size;
    UCHAR *out;
    NDIS_STATUS rc;
    if (!InterlockedExchange(&a->peer, 0))
        return;
    a->early_length = 0;
    a->pairwise = FALSE;
    c.adapter = a;
    p.DisconnectIndicationParameters.MacAddress = a->bssid;
    p.DisconnectIndicationParameters.DisassociationWABIReason = reason;
    if (GenerateWdiIndicationDisassociationFromIhv(&p, sizeof(c.header), &a->tlv, &size, &out) == NDIS_STATUS_SUCCESS) {
        brcm_indicate(&c, WDI_INDICATION_DISASSOCIATION, NDIS_STATUS_SUCCESS, TRUE, out, size);
        FreeGenerated(out);
    }
    InterlockedExchange(&a->peer_deleting, 1);
    a->data.PeerDeleteIndication(a->data_handle, 0, 1, &rc);
    if (rc != NDIS_STATUS_PENDING)
        InterlockedExchange(&a->peer_deleting, 0);
    if (a->signal_active && !a->removed && NT_SUCCESS(brcm_wifi_tx_signals(a->wifi, a->signal_flags)))
        a->signal_active = FALSE;
}

static BOOLEAN address_in(const WDI_ADDRESS_LIST_CONTAINER *list, const UCHAR *addr)
{
    ULONG i;
    for (i = 0; i < list->ElementCount; ++i)
        if (RtlCompareMemory(list->pElements[i].Address, addr, 6) == 6)
            return TRUE;
    return FALSE;
}

static BOOLEAN cipher_in(const WDI_CIPHER_ALGORITHM_LIST_CONTAINER *list, WDI_CIPHER_ALGORITHM value)
{
    ULONG i;
    for (i = 0; i < list->ElementCount; ++i)
        if (list->pElements[i] == value)
            return TRUE;
    return FALSE;
}

static NDIS_STATUS connect(struct command *c, WDI_TASK_CONNECT_PARAMETERS *args)
{
    struct adapter *a = c->adapter;
    WDI_CONNECT_PARAMETERS_CONTAINER *p = &args->ConnectParameters;
    const WDI_SSID *ssid = p->SSIDList.pElements;
    BOOLEAN secure;
    ULONG i;
    ULONGLONG deadline = KeQueryInterruptTime() + 10ULL * 10000000;
    NTSTATUS rc = STATUS_CONNECTION_REFUSED;
    brcm_trace_connect(args);
    if (!a->radio || !a->port_created || a->peer || a->peer_deleting || !a->data_handle)
        return NDIS_STATUS_ADAPTER_NOT_READY;
    if (p->SSIDList.ElementCount != 1 || !ssid->ElementCount || ssid->ElementCount > 32 ||
        p->ConnectionSettings.HostFIPSModeEnabled || p->ConnectionSettings.MFPEnabled ||
        !p->AuthenticationAlgorithms.ElementCount || p->AssociationRequestVendorIE.ElementCount)
        return NDIS_STATUS_NOT_SUPPORTED;
    secure = FALSE;
    for (i = 0; i < p->AuthenticationAlgorithms.ElementCount; ++i)
        if (p->AuthenticationAlgorithms.pElements[i] == WDI_AUTH_ALGO_RSNA_PSK)
            secure = TRUE;
    if ((!secure && (p->AuthenticationAlgorithms.ElementCount != 1 ||
                     p->AuthenticationAlgorithms.pElements[0] != WDI_AUTH_ALGO_80211_OPEN)) ||
        !cipher_in(&p->UnicastCipherAlgorithms, secure ? WDI_CIPHER_ALGO_CCMP : WDI_CIPHER_ALGO_NONE) ||
        !cipher_in(&p->MulticastCipherAlgorithms, secure ? WDI_CIPHER_ALGO_CCMP : WDI_CIPHER_ALGO_NONE))
        return NDIS_STATUS_NOT_SUPPORTED;
    for (i = 0; i < args->PreferredBSSEntryList.ElementCount && KeQueryInterruptTime() < deadline; ++i) {
        static const UCHAR wildcard[6] = {255,255,255,255,255,255};
        WDI_CONNECT_BSS_ENTRY_CONTAINER *b = &args->PreferredBSSEntryList.pElements[i];
        UCHAR actual[6] = {0};
        const WDI_BYTE_BLOB *beacon = b->Optional.BeaconFrame_IsPresent ? &b->BeaconFrame : &b->ProbeResponseFrame;
        ULONGLONG until = min(deadline, KeQueryInterruptTime() + 4ULL * 10000000);
        BOOLEAN address_ok = !(b->BSSID.Address[0] & 1) && !address_in(&p->DisallowedBSSIDs, b->BSSID.Address) &&
            (!p->AllowedBSSIDs.ElementCount || address_in(&p->AllowedBSSIDs, wildcard) ||
             address_in(&p->AllowedBSSIDs, b->BSSID.Address));
        BOOLEAN security_ok = !beacon->ElementCount || brcm_frame_candidate(beacon->pElements, beacon->ElementCount, secure);
        if (!address_ok || !security_ok || b->ChannelInfo.ChannelNumber > 14 ||
            (b->PMKID.ElementCount && (!secure || b->PMKID.ElementCount != 16)) || b->AssociationRequestVendorIE.ElementCount) {
            brcm_trace_candidate(b, p->AllowedBSSIDs.ElementCount, p->DisallowedBSSIDs.ElementCount, address_ok, security_ok,
                                 STATUS_NOT_SUPPORTED);
            (void)association(c, b, secure, STATUS_NOT_SUPPORTED);
            continue;
        }
        a->bssid = b->BSSID;
        a->early_length = 0;
        a->associating = TRUE;
        rc = brcm_wifi_associate(a->wifi, ssid->pElements, ssid->ElementCount, b->BSSID.Address, secure,
                                 p->ConnectionSettings.ExcludeUnencrypted, b->PMKID.pElements);
        while (NT_SUCCESS(rc)) {
            int unused;
            if (c->cancelled) { rc = STATUS_CANCELLED; break; }
            rc = brcm_wifi_association_status(a->wifi, actual);
            if (rc != STATUS_PENDING)
                break;
            if (KeQueryInterruptTime() >= until) { rc = STATUS_IO_TIMEOUT; break; }
            rc = brcm_poll(a, 100, 0, &unused);
            if (rc == STATUS_IO_TIMEOUT)
                rc = STATUS_SUCCESS;
        }
        a->associating = FALSE;
        if (rc == STATUS_SUCCESS && RtlCompareMemory(actual, b->BSSID.Address, 6) != 6)
            rc = STATUS_CONNECTION_REFUSED;
        brcm_trace_candidate(b, p->AllowedBSSIDs.ElementCount, p->DisallowedBSSIDs.ElementCount, address_ok, security_ok, rc);
        if (rc == STATUS_SUCCESS) {
            a->secure = secure;
            a->pairwise = FALSE;
            a->bssid = b->BSSID;
            a->last_quality = min(b->SignalInfo.LinkQuality, 100);
            a->data.PeerCreateIndication(a->data_handle, c->header.PortId, 1, a->bssid);
            InterlockedExchange(&a->peer, 1);
        }
        if (association(c, b, secure, rc) != NDIS_STATUS_SUCCESS)
            rc = STATUS_INSUFFICIENT_RESOURCES;
        if (rc == STATUS_SUCCESS) {
            ULONG rate, size;
            UCHAR *out;
            WDI_INDICATION_LINK_STATE_CHANGE_PARAMETERS link = {0};
            link.LinkStateChangeParameters.PeerMACAddress = a->bssid;
            link.LinkStateChangeParameters.LinkQuality = (UCHAR)a->last_quality;
            if (NT_SUCCESS(brcm_wifi_rate(a->wifi, &rate))) {
                link.LinkStateChangeParameters.TxLinkSpeed = rate / 10;
                if (GenerateWdiIndicationLinkStateChangeFromIhv(&link, sizeof(c->header), &a->tlv, &size, &out) == NDIS_STATUS_SUCCESS) {
                    brcm_indicate(c, WDI_INDICATION_LINK_STATE_CHANGE, NDIS_STATUS_SUCCESS, TRUE, out, size);
                    FreeGenerated(out);
                }
            }
            return NDIS_STATUS_SUCCESS;
        }
        (void)brcm_wifi_leave(a->wifi);
        a->early_length = 0;
        brcm_station_down(a, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);
        if (c->cancelled)
            break;
    }
    return (NDIS_STATUS)rc;
}

static NDIS_STATUS key(struct adapter *a, BOOLEAN add, const WDI_CIPHER_KEY_TYPE_STRUCT *type, ULONG id,
                       const WDI_MAC_ADDRESS *address, const UCHAR *material, ULONG length, const UCHAR *rsc)
{
    static const UCHAR group[6] = {255,255,255,255,255,255};
    BOOLEAN pairwise = type->KeyType == WDI_CIPHER_KEY_TYPE_PAIRWISE_KEY;
    const UCHAR *peer = address ? address->Address : (pairwise ? a->bssid.Address : group);
    NDIS_STATUS rc;
    if (type->CipherAlgorithm != WDI_CIPHER_ALGO_CCMP ||
        (!pairwise && type->KeyType != WDI_CIPHER_KEY_TYPE_GROUP_KEY) || type->Static ||
        (pairwise && (!a->peer || RtlCompareMemory(peer, a->bssid.Address, 6) != 6)))
        return NDIS_STATUS_NOT_SUPPORTED;
    rc = brcm_wifi_station_key(a->wifi, add, pairwise, id, peer, material, length, rsc);
    if (rc == NDIS_STATUS_SUCCESS && pairwise)
        a->pairwise = add;
    return rc;
}

NDIS_STATUS brcm_station_request(struct command *c)
{
    struct adapter *a = c->adapter;
    ULONG i;
    NDIS_STATUS rc;
    if (c->header.PortId != 0)
        return NDIS_STATUS_INVALID_PORT;
    switch (c->oid) {
    case OID_WDI_TASK_CONNECT: {
        WDI_TASK_CONNECT_PARAMETERS p = {0};
        rc = ParseWdiTaskConnectToIhv(c->size, c->input, &a->tlv, &p);
        if (rc == NDIS_STATUS_SUCCESS) rc = connect(c, &p);
        CleanupParsedWdiTaskConnectToIhv(&p);
        return rc;
    }
    case OID_WDI_TASK_DISCONNECT: {
        WDI_TASK_DISCONNECT_PARAMETERS p = {0};
        rc = ParseWdiTaskDisconnectToIhv(c->size, c->input, &a->tlv, &p);
        if (rc == NDIS_STATUS_SUCCESS && a->peer) {
            rc = brcm_wifi_leave(a->wifi);
            brcm_station_down(a, WDI_ASSOC_STATUS_DISASSOCIATED_BY_HOST);
        }
        CleanupParsedWdiTaskDisconnectToIhv(&p);
        return rc;
    }
    case OID_WDI_SET_ADD_CIPHER_KEYS: {
        WDI_SET_ADD_CIPHER_KEYS_PARAMETERS p = {0};
        rc = ParseWdiSetAddCipherKeysToIhv(c->size, c->input, &a->tlv, &p);
        for (i = 0; rc == NDIS_STATUS_SUCCESS && i < p.SetCipherKey.ElementCount; ++i) {
            WDI_SET_ADD_CIPHER_KEYS_CONTAINER *k = &p.SetCipherKey.pElements[i];
            if (!k->Optional.CCMPKey_IsPresent || k->CCMPKey.ElementCount != BRCMF_CCMP_KEY_SIZE)
                rc = NDIS_STATUS_INVALID_DATA;
            else rc = key(a, TRUE, &k->CipherKeyTypeInfo, k->CipherKeyID.CipherKeyID,
                          k->Optional.PeerMacAddress_IsPresent ? &k->PeerMacAddress : NULL,
                          k->CCMPKey.pElements, k->CCMPKey.ElementCount,
                          k->Optional.ReceiveSequenceCount_IsPresent ? k->ReceiveSequenceCount.ReceiveSequenceCount : NULL);
        }
        CleanupParsedWdiSetAddCipherKeysToIhv(&p);
        return rc;
    }
    case OID_WDI_SET_DELETE_CIPHER_KEYS: {
        WDI_SET_DELETE_CIPHER_KEYS_PARAMETERS p = {0};
        rc = ParseWdiSetDeleteCipherKeysToIhv(c->size, c->input, &a->tlv, &p);
        for (i = 0; rc == NDIS_STATUS_SUCCESS && i < p.CipherKeyInfo.ElementCount; ++i) {
            WDI_SET_DELETE_CIPHER_KEYS_CONTAINER *k = &p.CipherKeyInfo.pElements[i];
            rc = key(a, FALSE, &k->CipherKeyTypeInfo, k->CipherKeyID.CipherKeyID,
                     k->Optional.PeerMacAddress_IsPresent ? &k->PeerMacAddress : NULL, NULL, 0, NULL);
        }
        CleanupParsedWdiSetDeleteCipherKeysToIhv(&p);
        return rc;
    }
    default: {
        WDI_SET_PRIVACY_EXEMPTION_LIST_PARAMETERS p = {0};
        rc = ParseWdiSetPrivacyExemptionListToIhv(c->size, c->input, &a->tlv, &p);
        for (i = 0; rc == NDIS_STATUS_SUCCESS && i < p.PrivacyExemptionEntry.ElementCount; ++i) {
            WDI_PRIVACY_EXEMPTION_LIST_CONTAINER *e = &p.PrivacyExemptionEntry.pElements[i];
            if (e->EtherType != RtlUshortByteSwap(0x888e) || e->ExemptionActionType != WDI_EXEMPT_ON_KEY_MAPPING_KEY_UNAVAILABLE)
                rc = NDIS_STATUS_NOT_SUPPORTED;
        }
        CleanupParsedWdiSetPrivacyExemptionListToIhv(&p);
        return rc;
    }
    }
}
