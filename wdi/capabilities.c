/* SPDX-License-Identifier: ISC */
#include "adapter.h"

NDIS_STATUS brcm_capabilities(struct adapter *a, ULONG *length, UCHAR **output)
{
    WDI_GET_ADAPTER_CAPABILITIES_PARAMETERS cap = {0};
    WDI_STATION_ATTRIBUTES_CONTAINER *sta = &cap.StationAttributes;
    WDI_INTERFACE_CAPABILITIES *interface = &cap.InterfaceAttributes.InterfaceCapabilities;
    WDI_DATAPATH_CAPABILITIES *data = &cap.DatapathAttributes.DataPathCapabilities;
    static WDI_ALGO_PAIRS algorithms[] = {
        { WDI_AUTH_ALGO_80211_OPEN, WDI_CIPHER_ALGO_NONE },
        { WDI_AUTH_ALGO_RSNA_PSK, WDI_CIPHER_ALGO_CCMP }
    };
    static CHAR firmware[] = "brcmfmac43143";
    static const UCHAR rates[] = {2,4,11,22,12,18,24,36,48,72,96,108};
    WDI_DATA_RATE_LIST rate_list[RTL_NUMBER_OF(rates)] = {0};
    WDI_PHY_TYPE type = WDI_PHY_TYPE_ERP;
    WDI_PHY_INFO_CONTAINER phy = {0};
    WDI_BAND_INFO_CONTAINER band = {0};
    WDI_CHANNEL_MAPPING_ENTRY map[14] = {0};
    ULONG width = 20, count, i;
    /* Report the 0 dBm (1 mW) target supported by the Broadcom qtxpower
     * interface. The regulatory maximum may change with the channel. */
    ULONG minimum_power_mw = 1;
    UCHAR channels[14];
    NTSTATUS status = brcm_wifi_channels(a->wifi, channels, &count);
    if (!NT_SUCCESS(status))
        return (NDIS_STATUS)status;
    interface->MTUSize = 1500;
    interface->MaxMultiCastListSize = 32;
    RtlCopyMemory(interface->Address.Address, a->mac, 6);
    interface->MaxRxRate = interface->MaxTxRate = 54000;
    interface->HardwareRadioState = TRUE;
    interface->SoftwareRadioState = a->radio;
    interface->NumChannels = interface->NumRxStreams = interface->NumTxStreams = 1;
    cap.InterfaceAttributes.FirmwareVersion.ElementCount = sizeof(firmware);
    cap.InterfaceAttributes.FirmwareVersion.pElements = firmware;
    sta->StationCapabilities.ScanSSIDListSize = 1;
    sta->StationCapabilities.DesiredSSIDListSize = sta->StationCapabilities.DesiredBSSIDListSize = 1;
    sta->StationCapabilities.PrivacyExemptionListSize = 4;
    sta->StationCapabilities.KeyMappingTableSize = 1;
    sta->StationCapabilities.DefaultKeyTableSize = 4;
    sta->StationCapabilities.MaxNumPerSTA = 1;
    sta->Optional.UnicastAlgorithms_IsPresent = sta->Optional.MulticastDataAlgorithms_IsPresent = TRUE;
    sta->UnicastAlgorithms.ElementCount = sta->MulticastDataAlgorithms.ElementCount = RTL_NUMBER_OF(algorithms);
    sta->UnicastAlgorithms.pElements = sta->MulticastDataAlgorithms.pElements = algorithms;
    cap.Optional.CommunicationAttributes_IsPresent = TRUE;
    cap.CommunicationAttributes.Optional.CommunicationCapabilities_IsPresent = TRUE;
    cap.CommunicationAttributes.CommunicationCapabilities.MaxCommandSize = 65535;
    cap.Optional.DatapathAttributes_IsPresent = TRUE;
    cap.DatapathAttributes.Optional.DataPathCapabilities_IsPresent = TRUE;
    cap.Optional.VirtualizationAttributes_IsPresent = TRUE;
    cap.VirtualizationAttributes.VirtualizationCapabilities.ExtSTACount = 1;
    cap.VirtualizationAttributes.VirtualizationCapabilities.SimultaneousMultiChannelOperationLimit = 1;
    cap.VirtualizationAttributes.VirtualizationCapabilities.SimultaneousSTAWFDClientCount = 1;
    cap.Optional.OsPowerMgmtFeatures_IsPresent = a->tlv.PeerVersion >= WDI_VERSION_1_1_6;
    data->InterconnectType = WDI_INTERCONNECT_MESSAGE_BASED;
    data->MaxNumPeers = 2;
    data->TxTargetPriorityQueueing = TRUE;
    data->TxExplicitSendCompleteFlagRequired = TRUE;
    data->TxMaxScatterGatherElementsPerFrame = 64;
    data->TxFrameSizeGranularity = 1;
    data->RxMaxThroughput = 108;
    cap.Optional.BandInfo_IsPresent = TRUE;
    cap.BandInfo.ElementCount = 1;
    cap.BandInfo.pElements = &band;
    band.BandCapabilities.BandID = WDI_BAND_ID_2400;
    band.BandCapabilities.BandState = TRUE;
    band.ValidPhyTypes.ElementCount = band.ChannelWidthList.ElementCount = 1;
    band.ValidPhyTypes.pElements = &type;
    band.ChannelWidthList.pElements = &width;
    for (i = 0; i < count; ++i) {
        map[i].ChannelNumber = channels[i];
        map[i].ChannelCenterFrequency = channels[i] == 14 ? 2484 : 2407 + 5 * channels[i];
    }
    band.ValidChannelTypes.ElementCount = count;
    band.ValidChannelTypes.pElements = map;
    cap.Optional.PhyInfo_IsPresent = TRUE;
    cap.PhyInfo.ElementCount = 1;
    cap.PhyInfo.pElements = &phy;
    phy.PhyCapabilities.PhyType = type;
    phy.PhyCapabilities.MPDUMaxLength = 2346;
    phy.TxPowerLevelList.ElementCount = 1;
    phy.TxPowerLevelList.pElements = &minimum_power_mw;
    for (i = 0; i < RTL_NUMBER_OF(rates); ++i) {
        rate_list[i].DataRateFlag = WDI_DATA_RATE_RX_RATE | WDI_DATA_RATE_TX_RATE;
        rate_list[i].DataRateValue = rates[i];
    }
    phy.DataRateList.ElementCount = RTL_NUMBER_OF(rates);
    phy.DataRateList.pElements = rate_list;
    return GenerateWdiGetAdapterCapabilitiesFromIhv(&cap, 0, &a->tlv, length, output);
}
