@ stdcall -arch=win64 WlanConnectWithInput() wlanhlp_not_supported
@ stdcall -arch=win64 WlanGenerateProfileXmlBasicSettings() wlanhlp_not_supported
@ stdcall -arch=win64 WlanGetProfileEapUserDataInfo() wlanhlp_not_supported
@ stdcall WlanInternalScan(ptr ptr ptr ptr)
@ stdcall -arch=win64 WlanIsNetworkSuppressed() wlanhlp_success
@ stdcall -arch=win64 WlanIsUIRequestPending() wlanhlp_success
@ stdcall -arch=win64 WlanParseProfileXmlBasicSettings() wlanhlp_not_supported
@ stdcall WlanPrivateGetAvailableNetworkList(ptr long ptr ptr)
@ stdcall WlanQueryCreateAllUserProfileRestricted(ptr ptr)
@ stdcall -arch=win64 WlanRemoveUIForwardingNetworkList() wlanhlp_success
@ stdcall -arch=win64 WlanSendUIResponse() wlanhlp_not_supported
@ stdcall -arch=win64 WlanSetUIForwardingNetworkList() wlanhlp_success
