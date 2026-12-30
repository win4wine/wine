@ stub NetAddAlternateComputerName
@ stub NetEnumerateComputerNames
@ stdcall NetGetJoinInformation( wstr ptr ptr )
@ stub NetGetJoinableOUs
@ stdcall NetJoinDomain(wstr wstr wstr wstr wstr long) netapi32.NetJoinDomain
@ stub NetRemoveAlternateComputerName
@ stdcall NetRenameMachineInDomain(wstr wstr wstr wstr long) netapi32.NetRenameMachineInDomain
@ stub NetSetPrimaryComputerName
@ stdcall NetUnjoinDomain(wstr wstr wstr long) netapi32.NetUnjoinDomain
@ stdcall NetUseAdd( str long ptr ptr )
@ stdcall NetUseDel( str str long )
@ stdcall NetUseEnum( str long ptr long ptr ptr ptr )
@ stdcall NetUseGetInfo( str str long ptr )
@ stdcall NetValidateName(wstr wstr wstr wstr long) netapi32.NetValidateName
@ stdcall NetWkstaGetInfo(wstr long ptr) netapi32.NetWkstaGetInfo
@ stub NetWkstaSetInfo
@ stub NetWkstaStatisticsGet
@ stub NetWkstaTransportAdd
@ stub NetWkstaTransportDel
@ stdcall NetWkstaTransportEnum( str long ptr long ptr ptr ptr )
@ stdcall NetWkstaUserEnum(wstr long ptr long ptr ptr ptr) netapi32.NetWkstaUserEnum
@ stdcall NetWkstaUserGetInfo(wstr long ptr) netapi32.NetWkstaUserGetInfo
@ stub NetWkstaUserSetInfo
