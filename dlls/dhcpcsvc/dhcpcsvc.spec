@ stdcall DhcpAcquireParameters(wstr)
@ stdcall DhcpAcquireParametersByBroadcast(wstr)
@ stdcall DhcpCApiCleanup()
@ stdcall DhcpCApiInitialize(ptr)
@ stub DhcpDeRegisterConnectionStateNotification
@ stub DhcpDeRegisterOptions
@ stub DhcpDeRegisterParamChange
@ stub DhcpDelPersistentRequestParams
@ stub DhcpEnumClasses
@ stdcall DhcpFallbackRefreshParams(wstr)
@ stub DhcpFreeMem
@ stub DhcpGetDhcpServicedConnctions
@ stub DhcpGetNotificationStatus
@ stdcall DhcpHandlePnPEvent(long long wstr ptr ptr)
@ stub DhcpLeaseIpAddress
@ stub DhcpLeaseIpAddressEx
@ stdcall DhcpNotifyConfigChange(wstr wstr long long long long long)
@ stdcall DhcpNotifyConfigChangeEx(wstr wstr long long long long long long)
@ stub DhcpNotifyMediaReconnected
@ stub DhcpOpenGlobalEvent
@ stub DhcpPersistentRequestParams
@ stub DhcpQueryHWInfo
@ stub DhcpRegisterConnectionStateNotification
@ stub DhcpRegisterOptions
@ stub DhcpRegisterParamChange
@ stub DhcpReleaseIpAddressLease
@ stub DhcpReleaseIpAddressLeaseEx
@ stub DhcpReleaseParameters
@ stub DhcpRemoveDNSRegistration
@ stub DhcpRenewIpAddressLease
@ stub DhcpRenewIpAddressLeaseEx
@ stub DhcpRequestCachedParams
@ stub DhcpRequestOptions
@ stdcall DhcpRequestParams(long ptr wstr ptr int64 int64 ptr ptr wstr)
@ stub DhcpSetMSFTVendorSpecificOptions
@ stdcall DhcpStaticRefreshParams(wstr)
@ stub DhcpUndoRequestParams
@ stub McastApiCleanup
@ stub McastApiStartup
@ stub McastEnumerateScopes
@ stub McastGenUID
@ stub McastReleaseAddress
@ stub McastRenewAddress
@ stub McastRequestAddress
@ stub ServiceMain
