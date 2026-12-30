/*
 * ndis.sys
 *
 * Copyright 2014 Austin English
 * Copyright 2016 André Hentschel
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <stdarg.h>
#include <stdlib.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winioctl.h"
#include "winsock2.h"
#include "ws2ipdef.h"
#include "iphlpapi.h"
#include "netioapi.h"
#include "ddk/wdm.h"
#include "ddk/ndis.h"
#include "winreg.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(ndis);

#define OID_GEN_PHYSICAL_MEDIUM      0x00010202
#define OID_GEN_XMIT_OK              0x00020101
#define OID_GEN_RCV_OK               0x00020102
#define OID_GEN_XMIT_ERROR           0x00020103
#define OID_GEN_RCV_ERROR            0x00020104
#define OID_GEN_DIRECTED_BYTES_XMIT  0x00020201
#define OID_GEN_DIRECTED_BYTES_RCV   0x00020207
#define OID_GEN_DIRECTED_FRAMES_RCV  0x00020208
#define OID_GEN_INIT_TIME_MS         0x00020213
#define OID_GEN_RESET_COUNTS         0x00020214
#define OID_GEN_MEDIA_SENSE_COUNTS   0x00020215
/* IOCTL_NDIS_RESERVED7's own item: the seconds since the medium connected */
#define OID_CONNECT_DURATION         0x00ffffff
/* in IOCTL_NDIS_RESERVED7's list: leave the OID out when there is no value */
#define OID_OPTIONAL                 0x80000000

static ULONGLONG start_time;

/* One value of IOCTL_NDIS_RESERVED7: its size, or 0 when there is none. */
static ULONG selected_value( DWORD oid, const MIB_IF_ROW2 *row, ULONGLONG *value )
{
    switch (oid)
    {
    case OID_GEN_LINK_SPEED:
        *value = row->TransmitLinkSpeed == ~(ULONG64)0 ? 0 : row->TransmitLinkSpeed / 100;
        return 4;
    case OID_GEN_MEDIA_IN_USE:
        *value = NdisMedium802_3;
        return 4;
    case OID_GEN_MEDIA_CONNECT_STATUS:
        *value = row->MediaConnectState == MediaConnectStateConnected ? 0 /* NdisMediaStateConnected */
                                                                       : 1 /* NdisMediaStateDisconnected */;
        return 4;
    case OID_GEN_PHYSICAL_MEDIUM:
        *value = row->PhysicalMediumType == NdisPhysicalMediumWirelessLan ? NdisPhysicalMediumWirelessLan
                                                                           : NdisPhysicalMediumUnspecified;
        return 4;
    case OID_GEN_XMIT_OK:
        *value = row->OutUcastPkts + row->OutNUcastPkts;
        return 8;
    case OID_GEN_RCV_OK:
        *value = row->InUcastPkts + row->InNUcastPkts;
        return 8;
    case OID_GEN_XMIT_ERROR:
        *value = row->OutErrors;
        return 8;
    case OID_GEN_RCV_ERROR:
        *value = row->InErrors;
        return 8;
    case OID_GEN_DIRECTED_BYTES_XMIT:
        *value = row->OutOctets;
        return 8;
    case OID_GEN_DIRECTED_BYTES_RCV:
        *value = row->InOctets;
        return 8;
    case OID_GEN_DIRECTED_FRAMES_RCV:
        *value = row->InUcastPkts;
        return 8;
    case OID_GEN_INIT_TIME_MS:
    case OID_GEN_RESET_COUNTS:
    case OID_GEN_MEDIA_SENSE_COUNTS:
        *value = 0;
        return 4;
    case OID_CONNECT_DURATION:
        if (row->MediaConnectState != MediaConnectStateConnected) return 0;
        *value = (GetTickCount64() - start_time) / 1000;
        return 4;
    }
    return 0;
}

static void query_global_stats(IRP *irp, const MIB_IF_ROW2 *netdev)
{
    IO_STACK_LOCATION *irpsp = IoGetCurrentIrpStackLocation( irp );
    void *response = MmGetSystemAddressForMdlSafe( irp->MdlAddress, NormalPagePriority );
    DWORD len = irpsp->Parameters.DeviceIoControl.OutputBufferLength;
    DWORD oid;

    if (irpsp->Parameters.DeviceIoControl.InputBufferLength != sizeof(oid))
    {
        irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        return;
    }
    oid = *(DWORD *)irp->AssociatedIrp.SystemBuffer;

    switch (oid)
    {
    case OID_GEN_MEDIA_SUPPORTED:
    case OID_GEN_MEDIA_IN_USE:
    {
        if (len < sizeof(NDIS_MEDIUM))
        {
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            break;
        }
        *(NDIS_MEDIUM *)response = netdev->MediaType;
        irp->IoStatus.Information = sizeof(netdev->MediaType);
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;
    }
    case OID_802_3_PERMANENT_ADDRESS:
    {
        irp->IoStatus.Information = netdev->PhysicalAddressLength;
        if (len < netdev->PhysicalAddressLength)
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        else
            memcpy( response, netdev->PermanentPhysicalAddress, sizeof(netdev->PermanentPhysicalAddress) );
        break;
    }
    case OID_802_3_CURRENT_ADDRESS:
    {
        irp->IoStatus.Information = netdev->PhysicalAddressLength;
        if (len < netdev->PhysicalAddressLength)
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
        else
            memcpy( response, netdev->PhysicalAddress, sizeof(netdev->PhysicalAddress) );
        break;

    }
    default:
    {
        ULONGLONG value = 0;
        ULONG size = selected_value( oid, netdev, &value );

        if (!size)
        {
            FIXME( "Unsupported OID %lx\n", oid );
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            break;
        }
        /* a counter fits a 32-bit buffer too */
        if (size == 8 && len >= 4 && len < 8) size = 4;
        if (len < size)
        {
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            break;
        }
        memcpy( response, &value, size );
        irp->IoStatus.Information = size;
        irp->IoStatus.Status = STATUS_SUCCESS;
        break;
    }
    }
}

/* IOCTL_NDIS_RESERVED7: Windows XP's connection status asks for several OIDs
 * at once, a list of OIDs, and gets each value as the OID, its size and the
 * value, one after another. An OID with OID_OPTIONAL is left out when there
 * is no value; another one fails the request. (Measured on Windows XP.)
 * IOCTL_NDIS_QUERY_SELECTED_STATS, which Windows 2000's connection status
 * asks, takes the same list and answers the same NDIS_STATISTICS_VALUE
 * entries (ntddndis.h). */
static void query_selected_stats( IRP *irp, const MIB_IF_ROW2 *netdev )
{
    IO_STACK_LOCATION *irpsp = IoGetCurrentIrpStackLocation( irp );
    const DWORD *oids = irp->AssociatedIrp.SystemBuffer;
    ULONG count = irpsp->Parameters.DeviceIoControl.InputBufferLength / sizeof(DWORD);
    ULONG len = irpsp->Parameters.DeviceIoControl.OutputBufferLength, pos = 0, i;
    BYTE *response = irp->MdlAddress ? MmGetSystemAddressForMdlSafe( irp->MdlAddress, NormalPagePriority ) : NULL;
    const MIB_IF_ROW2 row = *netdev;

    irp->IoStatus.Status = STATUS_SUCCESS;
    for (i = 0; i < count; i++)
    {
        ULONGLONG value = 0;
        ULONG size = selected_value( oids[i] & ~OID_OPTIONAL, &row, &value );

        TRACE( "oid %#lx size %lu value %#I64x\n", oids[i], size, value );
        if (!size)
        {
            if (oids[i] & OID_OPTIONAL) continue;
            irp->IoStatus.Status = STATUS_INVALID_PARAMETER;
            break;
        }
        if (!response || len - pos < 2 * sizeof(DWORD) + size)
        {
            irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        memcpy( response + pos, &oids[i], sizeof(DWORD) );
        memcpy( response + pos + sizeof(DWORD), &size, sizeof(DWORD) );
        memcpy( response + pos + 2 * sizeof(DWORD), &value, size );
        pos += 2 * sizeof(DWORD) + size;
    }
    irp->IoStatus.Information = irp->IoStatus.Status ? 0 : pos;
}

struct stats_request
{
    IRP *irp;
    MIB_IF_ROW2 netdev;
};

/* The interface's state and counters come from nsiproxy.sys, whose requests
 * this process serves too: they are read on another thread. */
static DWORD WINAPI stats_thread( void *arg )
{
    struct stats_request *request = arg;
    IO_STACK_LOCATION *irpsp = IoGetCurrentIrpStackLocation( request->irp );
    MIB_IF_ROW2 row = { .InterfaceLuid = request->netdev.InterfaceLuid };

    if (!GetIfEntry2( &row )) request->netdev = row;
    if (irpsp->Parameters.DeviceIoControl.IoControlCode == IOCTL_NDIS_QUERY_GLOBAL_STATS)
        query_global_stats( request->irp, &request->netdev );
    else
        query_selected_stats( request->irp, &request->netdev );
    IoCompleteRequest( request->irp, IO_NO_INCREMENT );
    free( request );
    return 0;
}

static NTSTATUS start_stats( IRP *irp, const MIB_IF_ROW2 *netdev )
{
    struct stats_request *request;
    HANDLE thread;

    if (!(request = malloc( sizeof(*request) ))) return STATUS_NO_MEMORY;
    request->irp = irp;
    request->netdev = *netdev;
    if (!(thread = CreateThread( NULL, 0, stats_thread, request, CREATE_SUSPENDED, NULL )))
    {
        free( request );
        return STATUS_NO_MEMORY;
    }
    IoMarkIrpPending( irp );
    ResumeThread( thread );
    CloseHandle( thread );
    return STATUS_PENDING;
}

/* NetBIOS over TCP/IP's requests (FILE_DEVICE_TRANSPORT) that Windows XP's
 * Network Connections' Repair makes, as nbtstat -R and -RR do: the remote
 * names' cache purged, the local names released and registered again. */
#define IOCTL_NETBT_PURGE_CACHE          CTL_CODE(FILE_DEVICE_TRANSPORT, 30, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_NETBT_NAME_RELEASE_REFRESH CTL_CODE(FILE_DEVICE_TRANSPORT, 51, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* An interface's NetBIOS over TCP/IP device. Wine has no NetBIOS name cache
 * and registers no names: purging and refreshing them has nothing to do. */
static NTSTATUS netbt_ioctl( DEVICE_OBJECT *device, IRP *irp )
{
    IO_STACK_LOCATION *irpsp = IoGetCurrentIrpStackLocation( irp );
    NTSTATUS status;

    switch (irpsp->Parameters.DeviceIoControl.IoControlCode)
    {
    case IOCTL_NETBT_PURGE_CACHE:
    case IOCTL_NETBT_NAME_RELEASE_REFRESH:
        TRACE( "ioctl %lx\n", irpsp->Parameters.DeviceIoControl.IoControlCode );
        status = STATUS_SUCCESS;
        break;
    default:
        FIXME( "NetBT ioctl %lx not supported\n", irpsp->Parameters.DeviceIoControl.IoControlCode );
        status = STATUS_NOT_SUPPORTED;
        break;
    }
    irp->IoStatus.Status = status;
    irp->IoStatus.Information = 0;
    IoCompleteRequest( irp, IO_NO_INCREMENT );
    return status;
}

static NTSTATUS WINAPI ndis_ioctl(DEVICE_OBJECT *device, IRP *irp)
{
    IO_STACK_LOCATION *irpsp = IoGetCurrentIrpStackLocation( irp );
    MIB_IF_ROW2 *netdev = device->DeviceExtension;
    NTSTATUS status;

    if (device->DeviceType == FILE_DEVICE_TRANSPORT) return netbt_ioctl( device, irp );

    TRACE( "ioctl %lx insize %lu outsize %lu\n",
           irpsp->Parameters.DeviceIoControl.IoControlCode,
           irpsp->Parameters.DeviceIoControl.InputBufferLength,
           irpsp->Parameters.DeviceIoControl.OutputBufferLength );

    switch (irpsp->Parameters.DeviceIoControl.IoControlCode)
    {
    case IOCTL_NDIS_QUERY_GLOBAL_STATS:
    case IOCTL_NDIS_QUERY_SELECTED_STATS:
    case IOCTL_NDIS_RESERVED7:
        if ((status = start_stats( irp, netdev )) == STATUS_PENDING) return status;
        irp->IoStatus.Status = status;
        break;
    default:
        FIXME( "ioctl %lx not supported\n", irpsp->Parameters.DeviceIoControl.IoControlCode );
        irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
        break;
    }

    status = irp->IoStatus.Status;
    IoCompleteRequest( irp, IO_NO_INCREMENT );
    return status;
}

static void add_key(const WCHAR *guidstrW, const MIB_IF_ROW2 *netdev)
{
    HKEY card_key;
    WCHAR keynameW[100];

    swprintf( keynameW, ARRAY_SIZE(keynameW), L"Software\\Microsoft\\Windows NT\\CurrentVersion\\NetworkCards\\%d", netdev->InterfaceIndex );
    if (RegCreateKeyExW( HKEY_LOCAL_MACHINE, keynameW, 0, NULL,
                 REG_OPTION_VOLATILE, KEY_ALL_ACCESS, NULL, &card_key, NULL ) == ERROR_SUCCESS)
    {
        RegSetValueExW( card_key, L"Description", 0, REG_SZ, (BYTE *)netdev->Description, (lstrlenW(netdev->Description) + 1) * sizeof(WCHAR) );
        RegSetValueExW( card_key, L"ServiceName", 0, REG_SZ, (BYTE *)guidstrW, (lstrlenW(guidstrW) + 1) * sizeof(WCHAR) );
        RegCloseKey( card_key );
    }
}

static int add_device(DRIVER_OBJECT *driver, const WCHAR *guidstrW, MIB_IF_ROW2 *netdev)
{
    WCHAR nameW[64], linkW[51];
    UNICODE_STRING name, link;
    DEVICE_OBJECT *device;
    NTSTATUS status;

    swprintf( nameW, ARRAY_SIZE(nameW), L"\\Device\\%s", guidstrW );
    RtlInitUnicodeString( &name, nameW );

    swprintf( linkW, ARRAY_SIZE(linkW), L"\\DosDevices\\%s", guidstrW );
    RtlInitUnicodeString( &link, linkW );

    if (!(status = IoCreateDevice( driver, sizeof(*netdev), &name, 0, 0, FALSE, &device )))
        status = IoCreateSymbolicLink( &link, &name );
    if (status)
    {
        FIXME( "failed to create device error %lx\n", status );
        return 0;
    }

    memcpy( device->DeviceExtension, netdev, sizeof(*netdev) );

    /* and its NetBIOS over TCP/IP device, which Windows' netbt.sys makes */
    swprintf( nameW, ARRAY_SIZE(nameW), L"\\Device\\NetBT_Tcpip_%s", guidstrW );
    RtlInitUnicodeString( &name, nameW );
    if (!IoCreateDevice( driver, sizeof(*netdev), &name, FILE_DEVICE_TRANSPORT, 0, FALSE, &device ))
        memcpy( device->DeviceExtension, netdev, sizeof(*netdev) );
    return 1;
}


static void create_network_devices(DRIVER_OBJECT *driver)
{
    MIB_IF_TABLE2 *table;
    ULONG i;

    if (GetIfTable2( &table ) != NO_ERROR)
        return;

    for (i = 0; i < table->NumEntries; i++)
    {
        GUID *guid = &table->Table[i].InterfaceGuid;
        WCHAR guidstrW[39];

        swprintf( guidstrW, ARRAY_SIZE(guidstrW), L"{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
                  guid->Data1, guid->Data2, guid->Data3, guid->Data4[0], guid->Data4[1],
                  guid->Data4[2], guid->Data4[3], guid->Data4[4], guid->Data4[5],
                  guid->Data4[6], guid->Data4[7] );

        if (add_device( driver, guidstrW, &table->Table[i] ))
            add_key( guidstrW, &table->Table[i] );
    }

    FreeMibTable( table );
}

static NTSTATUS WINAPI ndis_create(DEVICE_OBJECT *device, IRP *irp)
{
    irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest( irp, IO_NO_INCREMENT );
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI DriverEntry(DRIVER_OBJECT *driver, UNICODE_STRING *path)
{
    TRACE("(%p, %s)\n", driver, debugstr_w(path->Buffer));

    driver->MajorFunction[IRP_MJ_CREATE] = ndis_create;
    driver->MajorFunction[IRP_MJ_DEVICE_CONTROL] = ndis_ioctl;
    start_time = GetTickCount64();

    create_network_devices( driver );

    return STATUS_SUCCESS;
}

NDIS_STATUS WINAPI NdisAllocateMemoryWithTag(void **address, UINT length, ULONG tag)
{
    FIXME("(%p, %u, %lu): stub\n", address, length, tag);
    return NDIS_STATUS_FAILURE;
}

void WINAPI NdisAllocateSpinLock(NDIS_SPIN_LOCK *lock)
{
    FIXME("(%p): stub\n", lock);
}

void WINAPI NdisRegisterProtocol(NDIS_STATUS *status, NDIS_HANDLE *handle,
                                 NDIS_PROTOCOL_CHARACTERISTICS *prot, UINT len)
{
    FIXME("(%p, %p, %p, %u): stub\n", status, handle, prot, len);
    *status = NDIS_STATUS_FAILURE;
}

CCHAR WINAPI NdisSystemProcessorCount(void)
{
    SYSTEM_INFO si;

    TRACE("()\n");
    GetSystemInfo(&si);

    return si.dwNumberOfProcessors;
}
