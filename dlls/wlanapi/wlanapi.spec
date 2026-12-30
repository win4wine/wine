@ stdcall WlanAllocateMemory(long)
@ stdcall WlanCloseHandle(ptr ptr)
@ stdcall WlanConnect(ptr ptr ptr ptr)
@ stdcall WlanDeleteProfile(ptr ptr wstr ptr)
@ stdcall WlanDisconnect(ptr ptr ptr)
@ stdcall WlanEnumInterfaces(long ptr ptr)
@ stdcall WlanExtractPsdIEDataList(ptr long ptr wstr ptr ptr)
@ stdcall WlanFreeMemory(ptr)
@ stdcall WlanGetAvailableNetworkList(ptr ptr long ptr ptr)
@ stdcall WlanGetFilterList(ptr long ptr ptr)
@ stdcall WlanGetInterfaceCapability(ptr ptr ptr ptr)
@ stdcall WlanGetNetworkBssList(ptr ptr ptr long long ptr ptr)
@ stdcall WlanGetProfile(ptr ptr wstr ptr ptr ptr ptr)
@ stub WlanGetProfileCustomUserData
@ stdcall WlanGetProfileList(ptr ptr ptr ptr)
@ stdcall WlanGetSecuritySettings(ptr long ptr ptr ptr)
@ stdcall WlanHostedNetworkQueryProperty(ptr long ptr ptr ptr ptr)
@ stdcall WlanHostedNetworkQuerySecondaryKey(ptr ptr ptr ptr ptr ptr ptr)
@ stdcall WlanHostedNetworkQueryStatus(ptr ptr ptr)
@ stub WlanIhvControl
@ stdcall WlanOpenHandle(long ptr ptr ptr)
@ stub WlanQueryAutoConfigParameter
@ stdcall WlanQueryInterface(ptr ptr long ptr ptr ptr ptr)
@ stdcall WlanReasonCodeToString(long long ptr ptr)
@ stdcall WlanRegisterNotification(ptr long long ptr ptr ptr ptr)
@ stub WlanRenameProfile
@ stdcall WlanSaveTemporaryProfile(ptr ptr wstr wstr long long ptr)
@ stdcall WlanScan(ptr ptr ptr ptr ptr)
@ stub WlanSetAutoConfigParameter
@ stub WlanSetFilterList
@ stub WlanSetInterface
@ stub WlanSetProfile
@ stub WlanSetProfileCustomUserData
@ stub WlanSetProfileEapUserData
@ stub WlanSetProfileEapXmlUserData
@ stub WlanSetProfileList
@ stub WlanSetProfilePosition
@ stdcall WlanSetPsdIEDataList(ptr wstr ptr ptr)
@ stub WlanSetSecuritySettings
