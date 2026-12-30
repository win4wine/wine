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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winnls.h"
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
#define SWITCH_INTERVAL 1000 /* between the networks that are left and joined */

struct iface
{
    GUID guid;
    WCHAR description[256];
    char name[3 * IF_MAX_STRING_SIZE + 1]; /* Linux's */
    struct get_link_params link;
};

/* An access point, as the session's settings helper lists them. */
struct ap
{
    DOT11_SSID ssid;
    BYTE bssid[6];
    UINT quality;  /* percent */
    UINT channel;
    BOOL saved;    /* the network has a NetworkManager profile */
    DOT11_AUTH_ALGORITHM auth;
    DOT11_CIPHER_ALGORITHM cipher;
    const char *method; /* "wifi-connect"'s word for how the key is used */
};

#define MAX_APS 256
#define LIST_AGE 30000  /* an older list is read again when somebody asks for it */

/* The networks in range of an interface. NetworkManager scans by itself while
 * the interface is up; the list is read, and a scan done, in a thread. */
static struct scan
{
    GUID guid;
    BOOL used, running;
    DOT11_SSID target;         /* of the last WlanConnect */
    WLAN_CONNECTION_MODE mode;
    BOOL connecting;           /* it is at it */
    ULONGLONG cancelled;       /* when the user gave no key for it */
    BOOL announced;            /* the notifications tell of the network in use, */
    DOT11_SSID network;        /* this one or none */
    ULONGLONG time;
    unsigned int count;
    struct ap *aps;
} scans[MAX_IFACES];

static CRITICAL_SECTION scans_cs;
static CRITICAL_SECTION_DEBUG scans_cs_debug =
{
    0, 0, &scans_cs, { &scans_cs_debug.ProcessLocksList, &scans_cs_debug.ProcessLocksList },
    0, 0, { (DWORD_PTR)(__FILE__ ": scans_cs") }
};
static CRITICAL_SECTION scans_cs = { &scans_cs_debug, -1, 0, 0, 0, 0 };

enum job_type { JOB_LIST, JOB_SCAN, JOB_CONNECT, JOB_DISCONNECT, JOB_KEEP };

struct job
{
    enum job_type type;
    HMODULE module;
    struct iface iface;
    DOT11_SSID ssid;
};

static struct client
{
    DWORD source;
    WLAN_NOTIFICATION_CALLBACK callback;
    void *context;
} clients[MAX_CLIENTS];

static CRITICAL_SECTION clients_cs;
static CRITICAL_SECTION_DEBUG clients_cs_debug =
{
    0, 0, &clients_cs, { &clients_cs_debug.ProcessLocksList, &clients_cs_debug.ProcessLocksList },
    0, 0, { (DWORD_PTR)(__FILE__ ": clients_cs") }
};
static CRITICAL_SECTION clients_cs = { &clients_cs_debug, -1, 0, 0, 0, 0 };

/* Held while the callbacks run, one after the other. Not clients_cs: a program may
 * hold a lock of its own, which the callback waits for, while it opens or closes
 * another handle. Only ending the registration itself waits for its callback, as
 * the documentation of WlanRegisterNotification says. */
static CRITICAL_SECTION notify_cs;
static CRITICAL_SECTION_DEBUG notify_cs_debug =
{
    0, 0, &notify_cs, { &notify_cs_debug.ProcessLocksList, &notify_cs_debug.ProcessLocksList },
    0, 0, { (DWORD_PTR)(__FILE__ ": notify_cs") }
};
static CRITICAL_SECTION notify_cs = { &notify_cs_debug, -1, 0, 0, 0, 0 };
static CONDITION_VARIABLE callback_done = CONDITION_VARIABLE_INIT;
static const struct client *called;  /* whose callback runs, */
static DWORD called_thread;          /* in this thread */
static BOOL poll_running;
static HANDLE poll_event;     /* look now */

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
        if (!WideCharToMultiByte( CP_UTF8, 0, row->Alias, -1, iface->name, sizeof(iface->name), NULL, NULL )) continue;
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
static void ssid_profile( const DOT11_SSID *ssid, WCHAR name[256] )
{
    int len = MultiByteToWideChar( CP_UTF8, 0, (const char *)ssid->ucSSID, ssid->uSSIDLength, name, 255 );
    name[len] = 0;
}

static void get_profile( const struct iface *iface, WCHAR name[256] )
{
    DOT11_SSID ssid;

    get_ssid( iface, &ssid );
    ssid_profile( &ssid, name );
}

static DOT11_PHY_TYPE channel_phy( UINT channel )
{
    return channel > 14 ? dot11_phy_type_ofdm : dot11_phy_type_erp;
}

static DOT11_PHY_TYPE get_phy( const struct iface *iface )
{
    return channel_phy( iface->link.channel );
}

static BOOL same_ssid( const DOT11_SSID *a, const DOT11_SSID *b )
{
    return a->uSSIDLength == b->uSSIDLength && !memcmp( a->ucSSID, b->ucSSID, a->uSSIDLength );
}

/* what WORDS of nmcli mean: "WPA1 WPA2 802.1X"; Windows 7 has no name for WPA3 */
static void parse_security( const char *words, struct ap *ap )
{
    BOOL enterprise = strstr( words, "802.1X" ) != NULL;

    if (strstr( words, "WPA2" ) || strstr( words, "WPA3" ))
    {
        ap->auth = enterprise ? DOT11_AUTH_ALGO_RSNA : DOT11_AUTH_ALGO_RSNA_PSK;
        ap->method = strstr( words, "WPA2" ) ? "wpa-psk" : "sae";
        ap->cipher = DOT11_CIPHER_ALGO_CCMP;
    }
    else if (strstr( words, "WPA" ))
    {
        ap->auth = enterprise ? DOT11_AUTH_ALGO_WPA : DOT11_AUTH_ALGO_WPA_PSK;
        ap->method = "wpa-psk";
        ap->cipher = DOT11_CIPHER_ALGO_TKIP;
    }
    else
    {
        ap->auth = DOT11_AUTH_ALGO_80211_OPEN;
        ap->cipher = strstr( words, "WEP" ) ? DOT11_CIPHER_ALGO_WEP : DOT11_CIPHER_ALGO_NONE;
        if (ap->cipher == DOT11_CIPHER_ALGO_WEP) ap->method = "none";
    }
    if (enterprise) ap->method = NULL;
}

/* a line of "settings wifi-list": signal, channel, rate, BSSID, saved, SSID, security */
static BOOL parse_ap( const char *line, struct ap *ap )
{
    unsigned int rate, saved, bssid[6], byte, i;
    char hex[65];
    int used = 0;

    memset( ap, 0, sizeof(*ap) );
    if (sscanf( line, "%u %u %u %x:%x:%x:%x:%x:%x %u %64s%n", &ap->quality, &ap->channel, &rate, &bssid[0],
                &bssid[1], &bssid[2], &bssid[3], &bssid[4], &bssid[5], &saved, hex, &used ) != 11 || !used)
        return FALSE;
    for (i = 0; i < 6; i++) ap->bssid[i] = bssid[i];
    for (i = 0; hex[2 * i] && hex[2 * i + 1]; i++)
    {
        if (sscanf( hex + 2 * i, "%2x", &byte ) != 1) return FALSE;
        ap->ssid.ucSSID[i] = byte;
    }
    ap->ssid.uSSIDLength = i;
    ap->quality = min( ap->quality, 100 );
    ap->saved = saved;
    parse_security( line + used, ap );
    return i > 0;
}

/* Run the session's settings helper; its exit status, or -1. */
static int run_helper( const char *arg1, const char *arg2, const char *arg3, const char *arg4, const char *arg5 )
{
    char helper[1024], *argv[7];
    DWORD len = GetEnvironmentVariableA( "WIN4WINE_SETTINGS", helper, sizeof(helper) );

    if (!len || len >= sizeof(helper)) return -1;
    argv[0] = helper;
    argv[1] = (char *)arg1;
    argv[2] = (char *)arg2;
    argv[3] = (char *)arg3;
    argv[4] = (char *)arg4;
    argv[5] = (char *)arg5;
    argv[6] = NULL;
    return __wine_unix_spawnvp( argv, TRUE );
}

/* The access points from the helper; NULL when it has none to tell. */
static struct ap *read_aps( const struct iface *iface, BOOL scan, unsigned int *count )
{
    WCHAR dir[MAX_PATH], name[MAX_PATH];
    char line[512], *unix_name;
    struct ap *aps = NULL;
    FILE *file;
    int status;

    *count = 0;
    if (!GetTempPathW( MAX_PATH, dir ) || !GetTempFileNameW( dir, L"wln", 0, name )) return NULL;
    if ((unix_name = wine_get_unix_file_name( name )))
    {
        status = run_helper( scan ? "wifi-scan" : "wifi-list", iface->name, unix_name, NULL, NULL );
        HeapFree( GetProcessHeap(), 0, unix_name );
        if (status) WARN( "settings helper failed: %d\n", status );
        else if ((file = _wfopen( name, L"r" )))
        {
            if ((aps = malloc( MAX_APS * sizeof(*aps) )))
                while (*count < MAX_APS && fgets( line, sizeof(line), file ))
                    if (parse_ap( line, &aps[*count] )) ++*count;
            fclose( file );
        }
    }
    DeleteFileW( name );
    TRACE( "%s: %u access points\n", debugstr_a(iface->name), *count );
    return aps;
}

/* with scans_cs held */
static struct scan *get_scan( const GUID *guid )
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(scans); i++)
    {
        if (scans[i].used && !IsEqualGUID( &scans[i].guid, guid )) continue;
        scans[i].used = TRUE;
        scans[i].guid = *guid;
        return &scans[i];
    }
    return NULL;
}

/* The strongest access point of each network. */
static unsigned int get_networks( const GUID *guid, struct ap *networks )
{
    unsigned int i, j, count = 0;
    struct scan *scan;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( guid )))
        for (i = 0; i < scan->count; i++)
        {
            const struct ap *ap = &scan->aps[i];

            for (j = 0; j < count; j++)
                if (same_ssid( &networks[j].ssid, &ap->ssid ) && networks[j].auth == ap->auth &&
                    networks[j].cipher == ap->cipher) break;
            if (j == count) networks[count++] = *ap;
            else if (ap->quality > networks[j].quality) networks[j] = *ap;
        }
    LeaveCriticalSection( &scans_cs );
    return count;
}

static DWORD start_job( enum job_type type, const struct iface *iface, const DOT11_SSID *ssid );
static BOOL is_secured( const GUID *guid, const DOT11_SSID *ssid );
static void hide_unannounced( struct iface *ifaces, unsigned int count );

/* Have the list read when it is old; the notification tells when it is there. */
static void refresh_list( const struct iface *iface )
{
    struct scan *scan;
    BOOL old = FALSE;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( &iface->guid )))
        old = !scan->running && (!scan->time || GetTickCount64() - scan->time > LIST_AGE);
    LeaveCriticalSection( &scans_cs );
    if (old) start_job( JOB_LIST, iface, NULL );
}

DWORD wireless_enum( WLAN_INTERFACE_INFO_LIST **out )
{
    struct iface ifaces[MAX_IFACES];
    unsigned int i, count = get_ifaces( ifaces );
    WLAN_INTERFACE_INFO_LIST *list;
    DWORD size = offsetof( WLAN_INTERFACE_INFO_LIST, InterfaceInfo[max( count, 1 )] );

    if (!(list = WlanAllocateMemory( size ))) return ERROR_NOT_ENOUGH_MEMORY;
    hide_unannounced( ifaces, count );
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

/* The network in use, and those in range once the list has been read. */
DWORD wireless_networks( const GUID *guid, WLAN_AVAILABLE_NETWORK_LIST **out )
{
    struct iface ifaces[MAX_IFACES];
    unsigned int i, connected, count = get_ifaces( ifaces );
    const struct iface *iface = find_iface( ifaces, count, guid );
    WLAN_AVAILABLE_NETWORK_LIST *list;
    struct ap *aps;
    DOT11_SSID ssid;

    if (!iface) return ERROR_NOT_FOUND;
    hide_unannounced( ifaces, count );
    refresh_list( iface );
    if (!(aps = malloc( (MAX_APS + 1) * sizeof(*aps) ))) return ERROR_NOT_ENOUGH_MEMORY;
    count = connected = get_networks( guid, aps );
    if (iface->link.connected)
    {
        get_ssid( iface, &ssid );
        for (i = 0; i < count; i++)
            if (same_ssid( &aps[i].ssid, &ssid ) && (connected == count || aps[i].quality > aps[connected].quality))
                connected = i;
        if (connected == count)
        {
            struct ap *ap = &aps[count++];

            memset( ap, 0, sizeof(*ap) );
            ap->ssid = ssid;
            ap->channel = iface->link.channel;
            /* Linux tells the encryption only to an administrator */
            ap->auth = DOT11_AUTH_ALGO_RSNA_PSK;
            ap->cipher = DOT11_CIPHER_ALGO_CCMP;
        }
        aps[connected].quality = iface->link.quality;
        aps[connected].saved = TRUE;
    }
    if ((list = WlanAllocateMemory( offsetof( WLAN_AVAILABLE_NETWORK_LIST, Network[max( count, 1 )] ))))
    {
        memset( list, 0, offsetof( WLAN_AVAILABLE_NETWORK_LIST, Network[max( count, 1 )] ));
        list->dwNumberOfItems = count;
        for (i = 0; i < count; i++)
        {
            WLAN_AVAILABLE_NETWORK *network = &list->Network[i];

            if (aps[i].saved) ssid_profile( &aps[i].ssid, network->strProfileName );
            network->dot11Ssid = aps[i].ssid;
            network->dot11BssType = dot11_BSS_type_infrastructure;
            network->uNumberOfBssids = 1;
            network->bNetworkConnectable = TRUE;
            network->uNumberOfPhyTypes = 1;
            network->dot11PhyTypes[0] = channel_phy( aps[i].channel );
            network->wlanSignalQuality = aps[i].quality;
            network->bSecurityEnabled = aps[i].cipher != DOT11_CIPHER_ALGO_NONE;
            network->dot11DefaultAuthAlgorithm = aps[i].auth;
            network->dot11DefaultCipherAlgorithm = aps[i].cipher;
            if (aps[i].saved) network->dwFlags |= WLAN_AVAILABLE_NETWORK_HAS_PROFILE;
            if (iface->link.connected && i == connected) network->dwFlags |= WLAN_AVAILABLE_NETWORK_CONNECTED;
        }
    }
    free( aps );
    if (!list) return ERROR_NOT_ENOUGH_MEMORY;
    *out = list;
    return ERROR_SUCCESS;
}

/* The saved networks, those in range: Windows 7's windows look for the
 * networks of the list here. */
DWORD wireless_profiles( const GUID *guid, WLAN_PROFILE_INFO_LIST **out )
{
    WLAN_AVAILABLE_NETWORK_LIST *networks;
    WLAN_PROFILE_INFO_LIST *list;
    unsigned int i, j;
    DWORD ret, size;

    if ((ret = wireless_networks( guid, &networks ))) return ret;
    size = offsetof( WLAN_PROFILE_INFO_LIST, ProfileInfo[max( networks->dwNumberOfItems, 1 )] );
    if ((list = WlanAllocateMemory( size )))
    {
        memset( list, 0, size );
        for (i = 0; i < networks->dwNumberOfItems; i++)
        {
            const WCHAR *name = networks->Network[i].strProfileName;

            if (!(networks->Network[i].dwFlags & WLAN_AVAILABLE_NETWORK_HAS_PROFILE)) continue;
            for (j = 0; j < list->dwNumberOfItems; j++) if (!wcscmp( list->ProfileInfo[j].strProfileName, name )) break;
            if (j < list->dwNumberOfItems) continue;
            wcscpy( list->ProfileInfo[list->dwNumberOfItems++].strProfileName, name );
        }
    }
    WlanFreeMemory( networks );
    if (!list) return ERROR_NOT_ENOUGH_MEMORY;
    *out = list;
    return ERROR_SUCCESS;
}

DWORD wireless_capability( const GUID *guid, WLAN_INTERFACE_CAPABILITY **out )
{
    struct iface ifaces[MAX_IFACES];
    WLAN_INTERFACE_CAPABILITY *capability;

    if (!find_iface( ifaces, get_ifaces( ifaces ), guid )) return ERROR_NOT_FOUND;
    if (!(capability = WlanAllocateMemory( sizeof(*capability) ))) return ERROR_NOT_ENOUGH_MEMORY;
    memset( capability, 0, sizeof(*capability) );
    capability->interfaceType = wlan_interface_type_native_802_11;
    capability->bDot11DSupported = TRUE;
    capability->dwMaxDesiredSsidListSize = 1;
    capability->dwMaxDesiredBssidListSize = 1;
    capability->dwNumberOfSupportedPhys = 1;
    capability->dot11PhyTypes[0] = channel_phy( 1 );
    *out = capability;
    return ERROR_SUCCESS;
}

/* The access points, of the network SSID or of all. Without the beacons'
 * contents (the information elements), which NetworkManager does not give. */
DWORD wireless_bss( const GUID *guid, const DOT11_SSID *ssid, BOOL secured, WLAN_BSS_LIST **out )
{
    struct iface ifaces[MAX_IFACES];
    const struct iface *iface = find_iface( ifaces, get_ifaces( ifaces ), guid );
    WLAN_BSS_LIST *list;
    struct scan *scan;
    unsigned int i;
    DWORD size;

    if (!iface) return ERROR_NOT_FOUND;
    refresh_list( iface );
    EnterCriticalSection( &scans_cs );
    scan = get_scan( guid );
    size = offsetof( WLAN_BSS_LIST, wlanBssEntries[scan ? max( scan->count, 1 ) : 1] );
    if ((list = WlanAllocateMemory( size )))
    {
        memset( list, 0, size );
        for (i = 0; scan && i < scan->count; i++)
        {
            const struct ap *ap = &scan->aps[i];
            WLAN_BSS_ENTRY *entry = &list->wlanBssEntries[list->dwNumberOfItems];

            if (ssid && ssid->uSSIDLength &&
                (!same_ssid( &ap->ssid, ssid ) || !secured != (ap->cipher == DOT11_CIPHER_ALGO_NONE))) continue;
            entry->dot11Ssid = ap->ssid;
            memcpy( entry->dot11Bssid, ap->bssid, sizeof(entry->dot11Bssid) );
            entry->dot11BssType = dot11_BSS_type_infrastructure;
            entry->dot11BssPhyType = channel_phy( ap->channel );
            entry->lRssi = (LONG)ap->quality / 2 - 100;
            entry->uLinkQuality = ap->quality;
            entry->bInRegDomain = TRUE;
            entry->usBeaconPeriod = 100;
            entry->usCapabilityInformation = ap->cipher == DOT11_CIPHER_ALGO_NONE ? 0x01 : 0x11; /* ESS, privacy */
            if (ap->channel == 14) entry->ulChCenterFrequency = 2484000;
            else if (ap->channel > 14) entry->ulChCenterFrequency = 5000000 + ap->channel * 5000;
            else entry->ulChCenterFrequency = 2407000 + ap->channel * 5000;
            entry->ulIeOffset = sizeof(*entry);
            list->dwNumberOfItems++;
        }
        list->dwTotalSize = offsetof( WLAN_BSS_LIST, wlanBssEntries[list->dwNumberOfItems] );
    }
    LeaveCriticalSection( &scans_cs );
    if (!list) return ERROR_NOT_ENOUGH_MEMORY;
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
    unsigned int count = get_ifaces( ifaces );
    const struct iface *iface = find_iface( ifaces, count, guid );
    DWORD value;

    if (!iface) return ERROR_NOT_FOUND;
    hide_unannounced( ifaces, count );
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
    case wlan_intf_opcode_radio_state:
    {
        WLAN_RADIO_STATE state;

        memset( &state, 0, sizeof(state) );
        state.dwNumberOfPhys = 1;
        state.PhyRadioState[0].dot11SoftwareRadioState = dot11_radio_state_on;
        state.PhyRadioState[0].dot11HardwareRadioState = dot11_radio_state_on;
        return return_data( &state, sizeof(state), size, data );
    }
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
        /* as wireless_networks */
        if ((attr.wlanSecurityAttributes.bSecurityEnabled =
             is_secured( guid, &attr.wlanAssociationAttributes.dot11Ssid )))
        {
            attr.wlanSecurityAttributes.dot11AuthAlgorithm = DOT11_AUTH_ALGO_RSNA_PSK;
            attr.wlanSecurityAttributes.dot11CipherAlgorithm = DOT11_CIPHER_ALGO_CCMP;
        }
        else
        {
            attr.wlanSecurityAttributes.dot11AuthAlgorithm = DOT11_AUTH_ALGO_80211_OPEN;
            attr.wlanSecurityAttributes.dot11CipherAlgorithm = DOT11_CIPHER_ALGO_NONE;
        }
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
    EnterCriticalSection( &notify_cs );
    for (i = 0; i < ARRAY_SIZE(clients); i++)
    {
        struct client client;

        EnterCriticalSection( &clients_cs );
        client = clients[i];
        if (!(client.source & source)) client.callback = NULL;
        if (client.callback)
        {
            called = &clients[i];
            called_thread = GetCurrentThreadId();
        }
        LeaveCriticalSection( &clients_cs );
        if (!client.callback) continue;

        client.callback( &notification, client.context );

        EnterCriticalSection( &clients_cs );
        called = NULL;
        LeaveCriticalSection( &clients_cs );
        WakeAllConditionVariable( &callback_done );
    }
    LeaveCriticalSection( &notify_cs );
}

/* how SSID is connected: as WlanConnect was told, or else by a profile */
static WLAN_CONNECTION_MODE connection_mode( const GUID *guid, const DOT11_SSID *ssid )
{
    WLAN_CONNECTION_MODE mode = wlan_connection_mode_profile;
    struct scan *scan;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( guid )) && same_ssid( &scan->target, ssid )) mode = scan->mode;
    LeaveCriticalSection( &scans_cs );
    return mode;
}

static void set_target( const GUID *guid, const DOT11_SSID *ssid, WLAN_CONNECTION_MODE mode )
{
    struct scan *scan;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( guid )))
    {
        scan->target = *ssid;
        scan->mode = mode;
    }
    LeaveCriticalSection( &scans_cs );
}

static void set_connecting( const GUID *guid, BOOL connecting )
{
    struct scan *scan;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( guid ))) scan->connecting = connecting;
    LeaveCriticalSection( &scans_cs );
}

static void hide_link( struct iface *iface )
{
    memset( &iface->link.connected, 0, sizeof(iface->link) - offsetof( struct get_link_params, connected ));
}

/* Until connecting is over the interface counts as not connected: it has the
 * network's SSID before the key is found wrong, and while the user is asked
 * for the key again NetworkManager goes back to another network. And as on
 * Windows it is without a network for a while between two: TRUE when the
 * next look is to tell of the new one. */
static BOOL hide_new_networks( const struct iface *old, unsigned int old_count, struct iface *new, unsigned int count )
{
    BOOL again = FALSE;
    unsigned int i;

    EnterCriticalSection( &scans_cs );
    for (i = 0; i < count; i++)
    {
        const struct iface *was = find_iface( old, old_count, &new[i].guid );
        struct scan *scan = get_scan( &new[i].guid );
        DOT11_SSID ssid, old_ssid;

        if (!scan) continue;
        get_ssid( &new[i], &ssid );
        if (new[i].link.connected && was)
        {
            get_ssid( was, &old_ssid );
            if (!was->link.connected || !same_ssid( &ssid, &old_ssid ))
            {
                if (scan->connecting) hide_link( &new[i] );
                else if (was->link.connected)
                {
                    hide_link( &new[i] );
                    again = TRUE;
                }
            }
        }
        scan->announced = TRUE;
        get_ssid( &new[i], &scan->network );
    }
    LeaveCriticalSection( &scans_cs );
    return again;
}

/* For those who ask, a network counts once the notifications have told of it:
 * at one "disconnected" Windows 7 looks whether the adapter has a network. */
static void hide_unannounced( struct iface *ifaces, unsigned int count )
{
    unsigned int i;

    EnterCriticalSection( &scans_cs );
    for (i = 0; i < count; i++)
    {
        const struct scan *scan = get_scan( &ifaces[i].guid );
        DOT11_SSID ssid;

        if (!scan || !scan->announced || !ifaces[i].link.connected) continue;
        get_ssid( &ifaces[i], &ssid );
        if (!same_ssid( &ssid, &scan->network )) hide_link( &ifaces[i] );
    }
    LeaveCriticalSection( &scans_cs );
}

static BOOL is_secured( const GUID *guid, const DOT11_SSID *ssid )
{
    struct scan *scan;
    unsigned int i;
    BOOL ret = TRUE;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( guid )))
        for (i = 0; i < scan->count; i++)
            if (same_ssid( &scan->aps[i].ssid, ssid )) ret = scan->aps[i].cipher != DOT11_CIPHER_ALGO_NONE;
    LeaveCriticalSection( &scans_cs );
    return ret;
}

static void notify_link( const struct iface *iface, BOOL connected )
{
    WLAN_CONNECTION_NOTIFICATION_DATA acm;
    WLAN_MSM_NOTIFICATION_DATA msm;

    memset( &msm, 0, sizeof(msm) );
    get_profile( iface, msm.strProfileName );
    get_ssid( iface, &msm.dot11Ssid );
    /* Windows 7's list has the network with its profile now, and does not take
     * it for left when the notification has another mode. */
    msm.wlanConnectionMode = connected ? connection_mode( &iface->guid, &msm.dot11Ssid ) : wlan_connection_mode_profile;
    msm.dot11BssType = dot11_BSS_type_infrastructure;
    memcpy( msm.dot11MacAddr, iface->link.bssid, sizeof(msm.dot11MacAddr) );
    msm.bSecurityEnabled = is_secured( &iface->guid, &msm.dot11Ssid );
    msm.bFirstPeer = connected;
    msm.bLastPeer = !connected;
    memset( &acm, 0, sizeof(acm) );
    acm.wlanConnectionMode = msm.wlanConnectionMode;
    wcscpy( acm.strProfileName, msm.strProfileName );
    acm.dot11Ssid = msm.dot11Ssid;
    acm.dot11BssType = dot11_BSS_type_infrastructure;
    acm.bSecurityEnabled = msm.bSecurityEnabled;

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

/* the result of connecting: REASON, a WLAN_REASON_CODE */
static void notify_connection( const struct iface *iface, DWORD code, const DOT11_SSID *ssid, DWORD reason )
{
    WLAN_CONNECTION_NOTIFICATION_DATA data;

    memset( &data, 0, sizeof(data) );
    data.wlanConnectionMode = connection_mode( &iface->guid, ssid );
    ssid_profile( ssid, data.strProfileName );
    data.dot11Ssid = *ssid;
    data.dot11BssType = dot11_BSS_type_infrastructure;
    data.bSecurityEnabled = is_secured( &iface->guid, ssid );
    data.wlanReasonCode = reason;
    notify( iface, WLAN_NOTIFICATION_SOURCE_ACM, code, &data, sizeof(data) );
}

static void list_job( const struct iface *iface, BOOL scan_first )
{
    WLAN_REASON_CODE reason = WLAN_REASON_CODE_UNKNOWN;
    unsigned int count;
    struct ap *aps = read_aps( iface, scan_first, &count );
    BOOL changed = FALSE;
    struct scan *scan;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( &iface->guid )))
    {
        scan->running = FALSE;
        scan->time = GetTickCount64();
        if (aps)
        {
            changed = count != scan->count || (count && memcmp( aps, scan->aps, count * sizeof(*aps) ));
            free( scan->aps );
            scan->aps = aps;
            scan->count = count;
        }
    }
    LeaveCriticalSection( &scans_cs );
    if (!scan) free( aps );

    if (changed) notify( iface, WLAN_NOTIFICATION_SOURCE_ACM, wlan_notification_acm_scan_list_refresh, NULL, 0 );
    if (scan_first && aps) notify( iface, WLAN_NOTIFICATION_SOURCE_ACM, wlan_notification_acm_scan_complete, NULL, 0 );
    else if (scan_first)
        notify( iface, WLAN_NOTIFICATION_SOURCE_ACM, wlan_notification_acm_scan_fail, &reason, sizeof(reason) );
}

/* The way to join SSID that needs a key and has no profile with one; NULL for
 * others. */
static const char *key_method( const GUID *guid, const DOT11_SSID *ssid )
{
    const char *method = NULL;
    struct scan *scan;
    unsigned int i;

    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( guid )))
        for (i = 0; i < scan->count; i++)
            if (same_ssid( &scan->aps[i].ssid, ssid ) && !scan->aps[i].saved) method = scan->aps[i].method;
    LeaveCriticalSection( &scans_cs );
    return method;
}

struct key_network
{
    const char *name, *method;
};

/* With KEY; the helper's exit status. */
static int connect_with_key( const WCHAR *key, void *arg )
{
    const struct key_network *network = arg;
    struct write_key_params params;
    NTSTATUS ret;

    WideCharToMultiByte( CP_UTF8, 0, key, -1, params.key, sizeof(params.key), NULL, NULL );
    ret = WINE_UNIX_CALL( unix_write_key, &params );
    SecureZeroMemory( params.key, sizeof(params.key) );
    if (ret)
    {
        WARN( "no file for the key: %#lx\n", ret );
        return -1;
    }
    return run_helper( "wifi-connect", network->name, "", network->method, params.path ); /* removes the file */
}

/* Connect to NAME, asking for its key when it needs one. The helper's exit
 * status: 0 connected, 4 still at it (the poll sees the end), others failed;
 * -1 without a helper, KEY_CANCELLED when the user gave no key. */
static int connect_network( const struct iface *iface, const DOT11_SSID *ssid, const char *name )
{
    struct key_network network = { name, key_method( &iface->guid, ssid ) };
    struct scan *scan;
    WCHAR profile[256];
    BOOL cancelled;
    int status;

    if (!network.method) return run_helper( "wifi-connect", name, "", NULL, NULL );
    ssid_profile( ssid, profile );
    status = ask_key( profile, !strcmp( network.method, "none" ), connect_with_key, &network, &cancelled );
    if (!cancelled) return status;
    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( &iface->guid ))) scan->cancelled = GetTickCount64();
    LeaveCriticalSection( &scans_cs );
    if (!close_wizard())
    {
        EnterCriticalSection( &scans_cs );
        if ((scan = get_scan( &iface->guid ))) scan->cancelled = 0;
        LeaveCriticalSection( &scans_cs );
    }
    if (!status || status == 4) /* cancelled while it went on */
    {
        run_helper( "wifi-autoconnect", name, "no", NULL, NULL );
        run_helper( "wifi-disconnect", name, NULL, NULL, NULL );
    }
    return KEY_CANCELLED;
}

static DWORD CALLBACK job_thread( void *arg )
{
    struct job *job = arg;
    HMODULE module = job->module;
    char ssid[sizeof(job->ssid.ucSSID) + 1];
    int status;

    SetThreadDescription( GetCurrentThread(), L"wine_wlanapi_job" );
    memcpy( ssid, job->ssid.ucSSID, job->ssid.uSSIDLength );
    ssid[job->ssid.uSSIDLength] = 0;
    switch (job->type)
    {
    case JOB_LIST:
    case JOB_SCAN:
        list_job( &job->iface, job->type == JOB_SCAN );
        break;
    case JOB_CONNECT:
        set_connecting( &job->iface.guid, TRUE );
        notify_connection( &job->iface, wlan_notification_acm_connection_start, &job->ssid, WLAN_REASON_CODE_SUCCESS );
        status = connect_network( &job->iface, &job->ssid, ssid );
        /* the network is for once, unless WlanSaveTemporaryProfile follows */
        if (!status && connection_mode( &job->iface.guid, &job->ssid ) != wlan_connection_mode_profile)
            run_helper( "wifi-autoconnect", ssid, "no", NULL, NULL );
        set_connecting( &job->iface.guid, FALSE );
        TRACE( "%s: %d\n", debugstr_a(ssid), status );
        if (!status) SetEvent( poll_event ); /* the poll tells of the connection */
        else if (status != 4) /* 4: still at it, the poll sees the end */
        {
            DWORD reason = status == KEY_CANCELLED ? WLAN_REASON_CODE_USER_CANCELLED : WLAN_REASON_CODE_UNKNOWN;

            notify_connection( &job->iface, wlan_notification_acm_connection_attempt_fail, &job->ssid, reason );
            notify_connection( &job->iface, wlan_notification_acm_connection_complete, &job->ssid, reason );
        }
        list_job( &job->iface, FALSE );
        break;
    case JOB_KEEP:
        status = run_helper( "wifi-autoconnect", ssid, "yes", NULL, NULL );
        TRACE( "%s: %d\n", debugstr_a(ssid), status );
        list_job( &job->iface, FALSE );
        break;
    case JOB_DISCONNECT:
        notify_connection( &job->iface, wlan_notification_acm_disconnecting, &job->ssid, WLAN_REASON_CODE_SUCCESS );
        status = run_helper( "wifi-disconnect", ssid, NULL, NULL, NULL );
        TRACE( "%s: %d\n", debugstr_a(ssid), status );
        SetEvent( poll_event );
        break;
    }
    free( job );
    FreeLibraryAndExitThread( module, 0 );
    return 0;
}

static DWORD start_job( enum job_type type, const struct iface *iface, const DOT11_SSID *ssid )
{
    struct scan *scan = NULL;
    struct job *job;
    HANDLE thread;
    DWORD ret;

    if (!(job = calloc( 1, sizeof(*job) ))) return ERROR_NOT_ENOUGH_MEMORY;
    job->type = type;
    job->iface = *iface;
    if (ssid) job->ssid = *ssid;
    if (type == JOB_LIST || type == JOB_SCAN)
    {
        BOOL running = TRUE;

        EnterCriticalSection( &scans_cs );
        if ((scan = get_scan( &iface->guid )) && !(running = scan->running)) scan->running = TRUE;
        LeaveCriticalSection( &scans_cs );
        if (running) /* its notification answers this one too */
        {
            free( job );
            return ERROR_SUCCESS;
        }
    }
    GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (const WCHAR *)job_thread, &job->module );
    if ((thread = CreateThread( NULL, 0, job_thread, job, 0, NULL )))
    {
        CloseHandle( thread );
        return ERROR_SUCCESS;
    }
    ret = GetLastError();
    if (scan)
    {
        EnterCriticalSection( &scans_cs );
        scan->running = FALSE;
        LeaveCriticalSection( &scans_cs );
    }
    FreeLibrary( job->module );
    free( job );
    return ret;
}

DWORD wireless_scan( const GUID *guid )
{
    struct iface ifaces[MAX_IFACES];
    const struct iface *iface = find_iface( ifaces, get_ifaces( ifaces ), guid );

    return iface ? start_job( JOB_SCAN, iface, NULL ) : ERROR_NOT_FOUND;
}

/* The network with the profile PROFILE (named by its SSID), or SSID's. */
DWORD wireless_connect( const GUID *guid, WLAN_CONNECTION_MODE mode, const WCHAR *profile, const DOT11_SSID *ssid )
{
    struct iface ifaces[MAX_IFACES];
    const struct iface *iface = find_iface( ifaces, get_ifaces( ifaces ), guid );
    DOT11_SSID name;

    if (!iface) return ERROR_NOT_FOUND;
    if (ssid) name = *ssid;
    else
    {
        char text[3 * 256];
        int len = WideCharToMultiByte( CP_UTF8, 0, profile, -1, text, sizeof(text), NULL, NULL );

        if (len < 2 || len > sizeof(name.ucSSID) + 1) return ERROR_NOT_FOUND;
        memset( &name, 0, sizeof(name) );
        name.uSSIDLength = len - 1;
        memcpy( name.ucSSID, text, len - 1 );
    }
    if (!name.uSSIDLength || name.uSSIDLength > sizeof(name.ucSSID)) return ERROR_INVALID_PARAMETER;
    set_target( guid, &name, mode );
    return start_job( JOB_CONNECT, iface, &name );
}

/* Save the profile that WlanConnect made for a new network. NetworkManager
 * has one anyway: it says from now on that the network is joined by itself. */
DWORD wireless_keep( const GUID *guid, const WCHAR *profile )
{
    struct iface ifaces[MAX_IFACES];
    const struct iface *iface = find_iface( ifaces, get_ifaces( ifaces ), guid );
    DOT11_SSID ssid;
    WCHAR name[256];

    if (!iface) return ERROR_NOT_FOUND;
    get_ssid( iface, &ssid );
    ssid_profile( &ssid, name );
    if (!iface->link.connected || wcscmp( name, profile )) return ERROR_INVALID_STATE;
    return start_job( JOB_KEEP, iface, &ssid );
}

/* The network in use, or while WlanConnect is at it the one that it connects
 * to: that is what Cancel in the wizard means. */
DWORD wireless_disconnect( const GUID *guid )
{
    struct iface ifaces[MAX_IFACES];
    const struct iface *iface = find_iface( ifaces, get_ifaces( ifaces ), guid );
    BOOL connecting = FALSE, cancelled = FALSE;
    DOT11_SSID ssid;
    struct scan *scan;

    if (!iface) return ERROR_NOT_FOUND;
    get_ssid( iface, &ssid );
    EnterCriticalSection( &scans_cs );
    if ((scan = get_scan( guid )))
    {
        /* the wizard that connect_network closed calls this too, with nothing to end */
        cancelled = scan->cancelled && GetTickCount64() - scan->cancelled < 5000;
        scan->cancelled = 0;
        if ((connecting = scan->connecting)) ssid = scan->target;
    }
    LeaveCriticalSection( &scans_cs );
    if (cancelled || (!connecting && !iface->link.connected)) return ERROR_SUCCESS;
    if (connecting && cancel_key()) return ERROR_SUCCESS;
    return start_job( JOB_DISCONNECT, iface, &ssid );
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
    unsigned int i, old_count = get_ifaces( old ), new_count;
    DWORD interval = POLL_INTERVAL;

    SetThreadDescription( GetCurrentThread(), L"wine_wlanapi_poll" );
    for (;;)
    {
        WaitForSingleObject( poll_event, interval );
        new_count = get_ifaces( new );
        EnterCriticalSection( &clients_cs );
        if (!has_clients()) break;
        LeaveCriticalSection( &clients_cs );
        interval = hide_new_networks( old, old_count, new, new_count ) ? SWITCH_INTERVAL : POLL_INTERVAL;
        notify_changes( old, old_count, new, new_count );
        memcpy( old, new, sizeof(old) );
        old_count = new_count;
    }
    poll_running = FALSE;
    EnterCriticalSection( &scans_cs );
    for (i = 0; i < ARRAY_SIZE(scans); i++) scans[i].announced = FALSE;
    LeaveCriticalSection( &scans_cs );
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
    if (!source)
        while (called == client && called_thread != GetCurrentThreadId())
            SleepConditionVariableCS( &callback_done, &clients_cs, INFINITE );
    if (client->callback && !poll_running)
    {
        HMODULE module;
        HANDLE thread;

        if (!poll_event) poll_event = CreateEventW( NULL, FALSE, FALSE, NULL );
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
