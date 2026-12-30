/*
 * The Linux wireless interfaces for wlanapi.dll (win4wine)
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
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "winsock2.h"
#include "ws2ipdef.h"
#include "iphlpapi.h"
#include "netioapi.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

#include "wlanapi.h"
#include "wireless.h"
#include "unixlib.h"

WINE_DEFAULT_DEBUG_CHANNEL(wlanapi);

#define MAX_IFACES 8
#define MAX_CLIENTS 16       /* the handles of main.c */
#define POLL_INTERVAL 3000   /* as netprofm's network list */

struct iface
{
    GUID guid;
    WCHAR description[256];
    struct get_link_params link;
};

static struct client
{
    DWORD source;
    WLAN_NOTIFICATION_CALLBACK callback;
    void *context;
} clients[MAX_CLIENTS];

/* Held while a callback runs: closing the handle waits for it, as in Windows. */
static CRITICAL_SECTION clients_cs;
static CRITICAL_SECTION_DEBUG clients_cs_debug =
{
    0, 0, &clients_cs, { &clients_cs_debug.ProcessLocksList, &clients_cs_debug.ProcessLocksList },
    0, 0, { (DWORD_PTR)(__FILE__ ": clients_cs") }
};
static CRITICAL_SECTION clients_cs = { &clients_cs_debug, -1, 0, 0, 0, 0 };
static BOOL poll_running;

static BOOL WINAPI init_unixlib( INIT_ONCE *once, void *param, void **context )
{
    return !__wine_init_unix_call();
}

BOOL wireless_enabled(void)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

    return win4wine_shell() == WIN4WINE_SHELL_WIN7 && InitOnceExecuteOnce( &once, init_unixlib, NULL, NULL );
}

static unsigned int get_ifaces( struct iface *ifaces )
{
    MIB_IF_TABLE2 *table;
    unsigned int count = 0;
    ULONG i;

    if (GetIfTable2( &table )) return 0;
    for (i = 0; i < table->NumEntries && count < MAX_IFACES; i++)
    {
        const MIB_IF_ROW2 *row = &table->Table[i];
        struct iface *iface = &ifaces[count];

        if (row->Type != IF_TYPE_IEEE80211) continue;
        memset( iface, 0, sizeof(*iface) );
        /* the GUID that netman and netprofm give the adapter */
        if (ConvertInterfaceLuidToGuid( &row->InterfaceLuid, &iface->guid )) continue;
        lstrcpynW( iface->description, row->Description, ARRAY_SIZE(iface->description) );
        iface->link.index = row->InterfaceIndex;
        if (WINE_UNIX_CALL( unix_get_link, &iface->link )) continue;
        count++;
    }
    FreeMibTable( table );
    return count;
}

static const struct iface *find_iface( const struct iface *ifaces, unsigned int count, const GUID *guid )
{
    unsigned int i;

    for (i = 0; i < count; i++) if (IsEqualGUID( &ifaces[i].guid, guid )) return &ifaces[i];
    return NULL;
}

static WLAN_INTERFACE_STATE iface_state( const struct iface *iface )
{
    return iface->link.connected ? wlan_interface_state_connected : wlan_interface_state_disconnected;
}

static void get_ssid( const struct iface *iface, DOT11_SSID *ssid )
{
    ssid->uSSIDLength = iface->link.ssid_len;
    memcpy( ssid->ucSSID, iface->link.ssid, sizeof(ssid->ucSSID) );
}

/* Windows names a network's profile by its SSID. */
static void get_profile( const struct iface *iface, WCHAR name[256] )
{
    int len = MultiByteToWideChar( CP_UTF8, 0, (const char *)iface->link.ssid, iface->link.ssid_len, name, 255 );
    name[len] = 0;
}

static DOT11_PHY_TYPE get_phy( const struct iface *iface )
{
    return iface->link.channel > 14 ? dot11_phy_type_ofdm : dot11_phy_type_erp;
}

DWORD wireless_enum( WLAN_INTERFACE_INFO_LIST **out )
{
    struct iface ifaces[MAX_IFACES];
    unsigned int i, count = get_ifaces( ifaces );
    WLAN_INTERFACE_INFO_LIST *list;
    DWORD size = offsetof( WLAN_INTERFACE_INFO_LIST, InterfaceInfo[max( count, 1 )] );

    if (!(list = WlanAllocateMemory( size ))) return ERROR_NOT_ENOUGH_MEMORY;
    memset( list, 0, size );
    list->dwNumberOfItems = count;
    for (i = 0; i < count; i++)
    {
        list->InterfaceInfo[i].InterfaceGuid = ifaces[i].guid;
        wcscpy( list->InterfaceInfo[i].strInterfaceDescription, ifaces[i].description );
        list->InterfaceInfo[i].isState = iface_state( &ifaces[i] );
    }
    *out = list;
    return ERROR_SUCCESS;
}

/* Only the network in use: the others need a scan. */
DWORD wireless_networks( const GUID *guid, WLAN_AVAILABLE_NETWORK_LIST **out )
{
    struct iface ifaces[MAX_IFACES];
    const struct iface *iface = find_iface( ifaces, get_ifaces( ifaces ), guid );
    WLAN_AVAILABLE_NETWORK_LIST *list;
    WLAN_AVAILABLE_NETWORK *network;

    if (!iface) return ERROR_NOT_FOUND;
    if (!(list = WlanAllocateMemory( sizeof(*list) ))) return ERROR_NOT_ENOUGH_MEMORY;
    memset( list, 0, sizeof(*list) );
    if (iface->link.connected)
    {
        list->dwNumberOfItems = 1;
        network = &list->Network[0];
        get_profile( iface, network->strProfileName );
        get_ssid( iface, &network->dot11Ssid );
        network->dot11BssType = dot11_BSS_type_infrastructure;
        network->uNumberOfBssids = 1;
        network->bNetworkConnectable = TRUE;
        network->uNumberOfPhyTypes = 1;
        network->dot11PhyTypes[0] = get_phy( iface );
        network->wlanSignalQuality = iface->link.quality;
        /* Linux tells the encryption only to an administrator */
        network->bSecurityEnabled = TRUE;
        network->dot11DefaultAuthAlgorithm = DOT11_AUTH_ALGO_RSNA_PSK;
        network->dot11DefaultCipherAlgorithm = DOT11_CIPHER_ALGO_CCMP;
        network->dwFlags = WLAN_AVAILABLE_NETWORK_CONNECTED | WLAN_AVAILABLE_NETWORK_HAS_PROFILE;
    }
    *out = list;
    return ERROR_SUCCESS;
}

static DWORD return_data( const void *value, DWORD len, DWORD *size, void **data )
{
    if (!(*data = WlanAllocateMemory( len ))) return ERROR_NOT_ENOUGH_MEMORY;
    memcpy( *data, value, len );
    *size = len;
    return ERROR_SUCCESS;
}

DWORD wireless_query( const GUID *guid, WLAN_INTF_OPCODE opcode, DWORD *size, void **data )
{
    struct iface ifaces[MAX_IFACES];
    const struct iface *iface = find_iface( ifaces, get_ifaces( ifaces ), guid );
    DWORD value;

    if (!iface) return ERROR_NOT_FOUND;
    switch (opcode)
    {
    case wlan_intf_opcode_autoconf_enabled:
    case wlan_intf_opcode_background_scan_enabled:
        value = TRUE;
        break;
    case wlan_intf_opcode_bss_type:
        value = dot11_BSS_type_any;
        break;
    case wlan_intf_opcode_interface_state:
        value = iface_state( iface );
        break;
    case wlan_intf_opcode_channel_number:
        if (!iface->link.connected) return ERROR_INVALID_STATE;
        value = iface->link.channel;
        break;
    case wlan_intf_opcode_rssi:
        if (!iface->link.connected) return ERROR_INVALID_STATE;
        value = iface->link.rssi;
        break;
    case wlan_intf_opcode_current_connection:
    {
        WLAN_CONNECTION_ATTRIBUTES attr;

        if (!iface->link.connected) return ERROR_INVALID_STATE;
        memset( &attr, 0, sizeof(attr) );
        attr.isState = wlan_interface_state_connected;
        attr.wlanConnectionMode = wlan_connection_mode_profile;
        get_profile( iface, attr.strProfileName );
        get_ssid( iface, &attr.wlanAssociationAttributes.dot11Ssid );
        attr.wlanAssociationAttributes.dot11BssType = dot11_BSS_type_infrastructure;
        memcpy( attr.wlanAssociationAttributes.dot11Bssid, iface->link.bssid, sizeof(DOT11_MAC_ADDRESS) );
        attr.wlanAssociationAttributes.dot11PhyType = get_phy( iface );
        attr.wlanAssociationAttributes.wlanSignalQuality = iface->link.quality;
        attr.wlanAssociationAttributes.ulRxRate = iface->link.rate;
        attr.wlanAssociationAttributes.ulTxRate = iface->link.rate;
        attr.wlanSecurityAttributes.bSecurityEnabled = TRUE; /* as wireless_networks */
        attr.wlanSecurityAttributes.dot11AuthAlgorithm = DOT11_AUTH_ALGO_RSNA_PSK;
        attr.wlanSecurityAttributes.dot11CipherAlgorithm = DOT11_CIPHER_ALGO_CCMP;
        return return_data( &attr, sizeof(attr), size, data );
    }
    default:
        FIXME( "opcode %#x\n", opcode );
        return ERROR_NOT_SUPPORTED;
    }
    return return_data( &value, sizeof(value), size, data );
}

static void notify( const struct iface *iface, DWORD source, DWORD code, void *data, DWORD size )
{
    WLAN_NOTIFICATION_DATA notification = { source, code, iface->guid, size, data };
    unsigned int i;

    TRACE( "%s source %#lx code %lu\n", debugstr_guid( &iface->guid ), source, code );
    for (i = 0; i < ARRAY_SIZE(clients); i++)
        if (clients[i].callback && (clients[i].source & source))
            clients[i].callback( &notification, clients[i].context );
}

static void notify_link( const struct iface *iface, BOOL connected )
{
    WLAN_CONNECTION_NOTIFICATION_DATA acm;
    WLAN_MSM_NOTIFICATION_DATA msm;

    memset( &msm, 0, sizeof(msm) );
    msm.wlanConnectionMode = wlan_connection_mode_profile;
    get_profile( iface, msm.strProfileName );
    get_ssid( iface, &msm.dot11Ssid );
    msm.dot11BssType = dot11_BSS_type_infrastructure;
    memcpy( msm.dot11MacAddr, iface->link.bssid, sizeof(msm.dot11MacAddr) );
    msm.bSecurityEnabled = TRUE;
    msm.bFirstPeer = connected;
    msm.bLastPeer = !connected;
    memset( &acm, 0, sizeof(acm) );
    acm.wlanConnectionMode = wlan_connection_mode_profile;
    wcscpy( acm.strProfileName, msm.strProfileName );
    acm.dot11Ssid = msm.dot11Ssid;
    acm.dot11BssType = dot11_BSS_type_infrastructure;
    acm.bSecurityEnabled = TRUE;

    notify( iface, WLAN_NOTIFICATION_SOURCE_MSM,
            connected ? wlan_notification_msm_connected : wlan_notification_msm_disconnected, &msm, sizeof(msm) );
    notify( iface, WLAN_NOTIFICATION_SOURCE_ACM,
            connected ? wlan_notification_acm_connection_complete : wlan_notification_acm_disconnected,
            &acm, sizeof(acm) );
}

/* what changed between two polls; OLD is the network that was left */
static void notify_changes( const struct iface *old, unsigned int old_count,
                            const struct iface *new, unsigned int new_count )
{
    unsigned int i;

    for (i = 0; i < old_count; i++)
        if (!find_iface( new, new_count, &old[i].guid ))
            notify( &old[i], WLAN_NOTIFICATION_SOURCE_ACM, wlan_notification_acm_interface_removal, NULL, 0 );
    for (i = 0; i < new_count; i++)
    {
        const struct iface *was = find_iface( old, old_count, &new[i].guid );
        BOOL same = was && was->link.connected && new[i].link.connected &&
                    was->link.ssid_len == new[i].link.ssid_len &&
                    !memcmp( was->link.ssid, new[i].link.ssid, sizeof(new[i].link.ssid) );

        if (!was) notify( &new[i], WLAN_NOTIFICATION_SOURCE_ACM, wlan_notification_acm_interface_arrival, NULL, 0 );
        if (was && was->link.connected && !same) notify_link( was, FALSE );
        if (new[i].link.connected && !same) notify_link( &new[i], TRUE );
        if (new[i].link.connected && (!same || was->link.quality != new[i].link.quality))
        {
            WLAN_SIGNAL_QUALITY quality = new[i].link.quality;
            notify( &new[i], WLAN_NOTIFICATION_SOURCE_MSM, wlan_notification_msm_signal_quality_change,
                    &quality, sizeof(quality) );
        }
    }
}

static BOOL has_clients(void)
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(clients); i++) if (clients[i].callback) return TRUE;
    return FALSE;
}

static DWORD CALLBACK poll_thread( void *module )
{
    struct iface old[MAX_IFACES], new[MAX_IFACES];
    unsigned int old_count = get_ifaces( old ), new_count;

    SetThreadDescription( GetCurrentThread(), L"wine_wlanapi_poll" );
    for (;;)
    {
        Sleep( POLL_INTERVAL );
        new_count = get_ifaces( new );
        EnterCriticalSection( &clients_cs );
        if (!has_clients()) break;
        notify_changes( old, old_count, new, new_count );
        LeaveCriticalSection( &clients_cs );
        memcpy( old, new, sizeof(old) );
        old_count = new_count;
    }
    poll_running = FALSE;
    LeaveCriticalSection( &clients_cs );
    FreeLibraryAndExitThread( module, 0 );
    return 0;
}

DWORD wireless_register( HANDLE handle, DWORD source, WLAN_NOTIFICATION_CALLBACK callback,
                         void *context, DWORD *previous )
{
    struct client *client = &clients[(ULONG_PTR)handle - 1];
    DWORD ret = ERROR_SUCCESS;

    if (source && !callback) return ERROR_INVALID_PARAMETER;
    EnterCriticalSection( &clients_cs );
    if (previous) *previous = client->source;
    client->source = source;
    client->callback = source ? callback : NULL;
    client->context = context;
    if (client->callback && !poll_running)
    {
        HMODULE module;
        HANDLE thread;

        GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (const WCHAR *)poll_thread, &module );
        if ((thread = CreateThread( NULL, 0, poll_thread, module, 0, NULL )))
        {
            poll_running = TRUE;
            CloseHandle( thread );
        }
        else
        {
            ret = GetLastError();
            FreeLibrary( module );
            memset( client, 0, sizeof(*client) );
        }
    }
    LeaveCriticalSection( &clients_cs );
    return ret;
}
