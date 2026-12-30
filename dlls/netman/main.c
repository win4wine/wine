/*
 * win4wine: Network Connections' connection manager (Windows' netman.dll)
 *
 * Windows 7's Network Connections folder (its netshell.dll) lists the
 * connections that the Network Connections service (netman.dll, in svchost)
 * gives through COM:
 *
 *   {BA126AE5-...} connection manager 2, its interface {FAEDCF69-...}:
 *       the 3rd method gives each connection's properties, a SAFEARRAY of
 *       VARIANTs, one per connection, each a SAFEARRAY of 12 VARIANTs in
 *       the order of NETCON_PROPERTIES_EX (measured on Windows 7)
 *       its interface {FAEDCF71-...}: the 1st method creates a connection
 *       of a class (the properties' item 8)
 *   {BA126AD1-...} connection manager: INetConnectionManager
 *   {BA126ADB-...} a LAN connection: INetConnection, INetConnection2 (its
 *       properties), IPersistNetConnection (its persisted data, the
 *       adapter's GUID) and INetLanConnection (its adapter), which the
 *       connection's properties and TCP/IP's settings use
 *
 * Network Connections sets a proxy blanket on each object and fails without
 * IClientSecurity.
 *
 * Windows XP's (its netshell.dll, from the user's XP files) uses the same
 * classes, and also:
 *
 *   {BA126AD8-...} the group policies, INetMachinePolicies, which it asks
 *       whether the user may change a connection
 *   the manager's IConnectionPointContainer: its sinks
 *       (INetConnectionNotifySink) are told of a connection whose state,
 *       addresses, name or properties change, as XP's service tells them
 *       (measured on XP SP3); the folder and the notification area's icons
 *       follow them
 *
 * and a connection's Disconnect and Connect disable and enable its device
 * (the Linux interface, through the session's settings helper).
 *
 * Wine has no such service. This module serves these classes in the
 * process instead (the prefix registers them in-process, with
 * "LocalServerInProcess", which combase honours for a request for a local
 * server). The connections are the network adapters' devices (setupapi
 * writes them for the Linux system's interfaces in the session) with their
 * connections' names; their state is the interface's.
 *
 * Copyright 2026 win4wine contributors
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

#define COBJMACROS
#include <stdarg.h>
#include <stdio.h>

#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "winuser.h"
#include "winternl.h"
#include "regstr.h"
#include "objbase.h"
#include "oleauto.h"
#include "winsock2.h"
#include "ws2ipdef.h"
#include "iphlpapi.h"
#include "netioapi.h"
#include "setupapi.h"
#include "netcon.h"
#include "ocidl.h"
#include "olectl.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(netman);

static const CLSID CLSID_ConnectionManager2 = {0xba126ae5,0x2166,0x11d1,{0xb1,0xd0,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const CLSID CLSID_LanConnection = {0xba126adb,0x2166,0x11d1,{0xb1,0xd0,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const CLSID CLSID_LanConnectionUi = {0x7007acc5,0x3202,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const CLSID CLSID_NetGroupPolicies = {0xba126ad8,0x2166,0x11d1,{0xb1,0xd0,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const IID IID_INetMachinePolicies = {0xfaedcf68,0x31fe,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const IID IID_IPersistNetConnection = {0xfaedcf59,0x31fe,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const IID IID_INetLanConnection = {0xfaedcf54,0x31fe,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const IID IID_INetConnection2 = {0xfaedcf6a,0x31fe,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const IID IID_ConnectionManager2 = {0xfaedcf69,0x31fe,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const IID IID_ConnectionCreator = {0xfaedcf71,0x31fe,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};
static const GUID GUID_NET_CLASS = {0x4d36e972,0xe325,0x11ce,{0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};

#define NETWORK_KEY L"System\\CurrentControlSet\\Control\\Network\\{4D36E972-E325-11CE-BFC1-08002BE10318}"

/* NETCON_SUBMEDIATYPE */
#define NCSM_LAN      1
#define NCSM_WIRELESS 2

/* the characteristics Windows 7 gives a LAN connection: all users,
 * renamable, home networking capable */
#define LAN_CHARACTERISTICS (NCCF_ALL_USERS | NCCF_ALLOW_RENAME | NCCF_HOMENET_CAPABLE)
/* the connection shows an icon in the notification area (Windows XP) */
#define NCCF_SHOW_ICON 0x0010

#define CONNECTION_PATH_LEN (ARRAY_SIZE(NETWORK_KEY) + 64)

/* Control\Network's Connection key of the adapter GUID */
static void connection_path( const GUID *guid, WCHAR *path )
{
    swprintf( path, CONNECTION_PATH_LEN, NETWORK_KEY L"\\{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}\\Connection",
              guid->Data1, guid->Data2, guid->Data3, guid->Data4[0], guid->Data4[1], guid->Data4[2],
              guid->Data4[3], guid->Data4[4], guid->Data4[5], guid->Data4[6], guid->Data4[7] );
}

struct connection
{
    GUID guid;
    WCHAR name[256];
    WCHAR device[256];
    NETCON_STATUS status;
    DWORD submedia;
};

/* whether the interface has a link (a cable, a wireless network) */
static BOOL media_connected( const GUID *guid )
{
    MIB_IF_ROW2 row = { 0 };

    if (ConvertInterfaceGuidToLuid( guid, &row.InterfaceLuid ) || GetIfEntry2( &row )) return TRUE;
    return row.MediaConnectState != MediaConnectStateDisconnected;
}

/* The interface's state, by its GUID (Wine names an adapter by its GUID). */
static NETCON_STATUS adapter_status( const GUID *guid, DWORD *submedia )
{
    IP_ADAPTER_ADDRESSES *list, *cursor;
    NETCON_STATUS status = NCS_HARDWARE_NOT_PRESENT;
    ULONG size = 0;
    WCHAR text[40];
    char name[40];

    StringFromGUID2( guid, text, ARRAY_SIZE(text) );
    WideCharToMultiByte( CP_ACP, 0, text, -1, name, sizeof(name), NULL, NULL );
    if (GetAdaptersAddresses( AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                              NULL, NULL, &size ) != ERROR_BUFFER_OVERFLOW) return status;
    if (!(list = malloc( size ))) return status;
    if (!GetAdaptersAddresses( AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                               NULL, list, &size ))
    {
        for (cursor = list; cursor; cursor = cursor->Next)
        {
            if (_stricmp( cursor->AdapterName, name )) continue;
            status = cursor->OperStatus == IfOperStatusUp && media_connected( guid )
                     ? NCS_CONNECTED : NCS_MEDIA_DISCONNECTED;
            if (cursor->IfType == IF_TYPE_IEEE80211) *submedia = NCSM_WIRELESS;
            break;
        }
    }
    free( list );
    return status;
}

static void query_string( HKEY key, const WCHAR *name, WCHAR *buffer, DWORD size )
{
    DWORD bytes = size * sizeof(WCHAR), type;

    buffer[0] = 0;
    if (RegQueryValueExW( key, name, NULL, &type, (BYTE *)buffer, &bytes ) || type != REG_SZ) buffer[0] = 0;
    buffer[size - 1] = 0;
}

/* The sessions whose Network Connections (netshell.dll) are XP's or Windows
 * 2000's, which share the info layout and the show icon characteristic. */
static BOOL xp_connections(void)
{
    return win4wine_shell() == WIN4WINE_SHELL_XP || win4wine_shell() == WIN4WINE_SHELL_WIN2K;
}

/* The connection's characteristics: Windows XP's show its icon in the
 * notification area when its Properties say so (ShowIcon). */
static DWORD connection_characteristics( const GUID *guid )
{
    WCHAR path[CONNECTION_PATH_LEN];
    DWORD show = 0, size = sizeof(show);

    if (!xp_connections()) return LAN_CHARACTERISTICS;
    connection_path( guid, path );
    RegGetValueW( HKEY_LOCAL_MACHINE, path, L"ShowIcon", RRF_RT_REG_DWORD, NULL, &show, &size );
    return LAN_CHARACTERISTICS | (show ? NCCF_SHOW_ICON : 0);
}

/* The network adapters' connections, as Windows' LAN class manager lists
 * them: the adapters' devices (their driver keys' NetCfgInstanceId and
 * DriverDesc) with their connections' names. */
static unsigned int read_connections( struct connection **out )
{
    SP_DEVINFO_DATA data = { sizeof(data) };
    struct connection *list = NULL, *grown;
    unsigned int count = 0;
    HDEVINFO set;
    HKEY network = NULL, key;
    WCHAR guid[40], path[64];
    DWORD i, flags;

    *out = NULL;
    set = SetupDiGetClassDevsW( &GUID_NET_CLASS, NULL, NULL, DIGCF_PRESENT );
    if (set == INVALID_HANDLE_VALUE) return 0;
    RegOpenKeyExW( HKEY_LOCAL_MACHINE, NETWORK_KEY, 0, KEY_READ, &network );
    for (i = 0; SetupDiEnumDeviceInfo( set, i, &data ); i++)
    {
        struct connection *connection;

        key = SetupDiOpenDevRegKey( set, &data, DICS_FLAG_GLOBAL, 0, DIREG_DRV, KEY_READ );
        if (key == INVALID_HANDLE_VALUE) continue;
        query_string( key, L"NetCfgInstanceId", guid, ARRAY_SIZE(guid) );
        if (!guid[0] || !(grown = realloc( list, (count + 1) * sizeof(*list) )))
        {
            RegCloseKey( key );
            continue;
        }
        list = grown;
        connection = &list[count];
        memset( connection, 0, sizeof(*connection) );
        CLSIDFromString( guid, &connection->guid );
        query_string( key, L"DriverDesc", connection->device, ARRAY_SIZE(connection->device) );
        RegCloseKey( key );
        if (!SetupDiGetDeviceRegistryPropertyW( set, &data, SPDRP_CONFIGFLAGS, NULL, (BYTE *)&flags,
                                                sizeof(flags), NULL )) flags = 0;
        swprintf( path, ARRAY_SIZE(path), L"%s\\Connection", guid );
        if (network && !RegOpenKeyExW( network, path, 0, KEY_READ, &key ))
        {
            query_string( key, L"Name", connection->name, ARRAY_SIZE(connection->name) );
            RegCloseKey( key );
        }
        connection->submedia = NCSM_LAN;
        connection->status = adapter_status( &connection->guid, &connection->submedia );
        if (flags & CONFIGFLAG_DISABLED) connection->status = NCS_DISCONNECTED;
        TRACE( "%s %s %s status %u\n", debugstr_guid(&connection->guid), debugstr_w(connection->name),
               debugstr_w(connection->device), connection->status );
        count++;
    }
    if (network) RegCloseKey( network );
    SetupDiDestroyDeviceInfoList( set );
    *out = list;
    return count;
}

static BOOL find_connection( const GUID *guid, struct connection *found )
{
    struct connection *list;
    unsigned int count = read_connections( &list ), i;
    BOOL ret = FALSE;

    for (i = 0; i < count && !ret; i++)
        if (IsEqualGUID( &list[i].guid, guid ))
        {
            *found = list[i];
            ret = TRUE;
        }
    free( list );
    return ret;
}

static WCHAR *co_strdup( const WCHAR *text )
{
    size_t size = (wcslen( text ) + 1) * sizeof(WCHAR);
    WCHAR *copy = CoTaskMemAlloc( size );
    if (copy) memcpy( copy, text, size );
    return copy;
}

/* ---- IClientSecurity ----------------------------------------------------
 * Windows' objects are proxies to the service, and Network Connections sets
 * their security (CoSetProxyBlanket) and fails when it cannot. These objects
 * are in the process: their blanket is taken and changes nothing. */

static HRESULT WINAPI security_QueryBlanket( IClientSecurity *iface, IUnknown *proxy, DWORD *authn, DWORD *authz,
                                            OLECHAR **principal, DWORD *level, DWORD *imp, void **auth, DWORD *caps )
{
    if (authn) *authn = RPC_C_AUTHN_WINNT;
    if (authz) *authz = RPC_C_AUTHZ_NONE;
    if (principal) *principal = NULL;
    if (level) *level = RPC_C_AUTHN_LEVEL_PKT_PRIVACY;
    if (imp) *imp = RPC_C_IMP_LEVEL_IMPERSONATE;
    if (auth) *auth = NULL;
    if (caps) *caps = EOAC_NONE;
    return S_OK;
}

static HRESULT WINAPI security_SetBlanket( IClientSecurity *iface, IUnknown *proxy, DWORD authn, DWORD authz,
                                          OLECHAR *principal, DWORD level, DWORD imp, void *auth, DWORD caps )
{
    TRACE( "(%p %lu %lu %lu %lu %#lx)\n", proxy, authn, authz, level, imp, caps );
    return S_OK;
}

static HRESULT WINAPI security_CopyProxy( IClientSecurity *iface, IUnknown *proxy, IUnknown **copy )
{
    return IUnknown_QueryInterface( proxy, &IID_IUnknown, (void **)copy );
}

/* One object's security for the static objects and the enumerators, whose
 * blanket the media manager of the network flyout sets too (RasMM.dll). */
static HRESULT WINAPI static_security_QueryInterface( IClientSecurity *iface, REFIID riid, void **ppv )
{
    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_IClientSecurity ))
    {
        *ppv = iface;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI static_security_AddRef( IClientSecurity *iface )
{
    return 2;
}

static ULONG WINAPI static_security_Release( IClientSecurity *iface )
{
    return 1;
}

static const IClientSecurityVtbl static_security_vtbl =
{
    static_security_QueryInterface, static_security_AddRef, static_security_Release,
    security_QueryBlanket, security_SetBlanket, security_CopyProxy,
};

static IClientSecurity static_security = { &static_security_vtbl };

static BOOL query_static_security( REFIID riid, void **ppv )
{
    if (!IsEqualIID( riid, &IID_IClientSecurity )) return FALSE;
    *ppv = &static_security;
    return TRUE;
}

/* ---- a LAN connection: INetConnection ----------------------------------- */

struct lan_connection
{
    INetConnection INetConnection_iface;
    IClientSecurity IClientSecurity_iface;
    const void **IPersistNetConnection_iface;
    const void **INetConnection2_iface;
    const void **INetLanConnection_iface;
    LONG ref;
    GUID guid;
};

static struct lan_connection *impl_from_INetConnection( INetConnection *iface )
{
    return CONTAINING_RECORD( iface, struct lan_connection, INetConnection_iface );
}

static HRESULT WINAPI lan_QueryInterface( INetConnection *iface, REFIID riid, void **ppv )
{
    struct lan_connection *This = impl_from_INetConnection( iface );

    TRACE( "(%p)->(%s %p)\n", This, debugstr_guid(riid), ppv );
    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_INetConnection ))
    {
        *ppv = &This->INetConnection_iface;
        INetConnection_AddRef( iface );
        return S_OK;
    }
    if (IsEqualIID( riid, &IID_IClientSecurity ))
    {
        *ppv = &This->IClientSecurity_iface;
        INetConnection_AddRef( iface );
        return S_OK;
    }
    if (IsEqualIID( riid, &IID_IPersistNetConnection ))
    {
        *ppv = &This->IPersistNetConnection_iface;
        INetConnection_AddRef( iface );
        return S_OK;
    }
    if (IsEqualIID( riid, &IID_INetLanConnection ))
    {
        *ppv = &This->INetLanConnection_iface;
        INetConnection_AddRef( iface );
        return S_OK;
    }
    if (IsEqualIID( riid, &IID_INetConnection2 ))
    {
        *ppv = &This->INetConnection2_iface;
        INetConnection_AddRef( iface );
        return S_OK;
    }
    FIXME( "interface %s\n", debugstr_guid(riid) );
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI lan_AddRef( INetConnection *iface )
{
    struct lan_connection *This = impl_from_INetConnection( iface );
    return InterlockedIncrement( &This->ref );
}

static ULONG WINAPI lan_Release( INetConnection *iface )
{
    struct lan_connection *This = impl_from_INetConnection( iface );
    ULONG ref = InterlockedDecrement( &This->ref );
    if (!ref) free( This );
    return ref;
}

/* ---- the connections' events -------------------------------------------
 * Windows' service tells the sinks that Network Connections' folder and its
 * status windows advise on the manager's connection point
 * ({FAEDCF5C-31FE-11D1-AAD2-00805FC1270E}, 13 methods) about the connections'
 * changes; measured on Windows XP: a renamed connection's GUID and name
 * (method 7), a connection's GUID and new status (8: a disabled one's
 * NCS_DISCONNECTED; an enabled one's status after method 9, the list's
 * refresh, and before method 10, its addresses' change).
 *
 * Here the sinks are this process's: each is told on the thread that
 * advised it (its window gets the events), as COM calls an apartment's
 * object. Changes that other processes or the Linux system make (an adapter
 * that comes or goes, a link, an address) are watched for every two seconds
 * while there are sinks. */

static const IID IID_INetConnectionNotifySink =
    {0xfaedcf5c,0x31fe,0x11d1,{0xaa,0xd2,0x00,0x80,0x5f,0xc1,0x27,0x0e}};

struct notify_sink;
struct notify_sink_vtbl
{
    HRESULT (WINAPI *QueryInterface)( struct notify_sink *iface, REFIID riid, void **ppv );
    ULONG (WINAPI *AddRef)( struct notify_sink *iface );
    ULONG (WINAPI *Release)( struct notify_sink *iface );
    HRESULT (WINAPI *ConnectionAdded)( struct notify_sink *iface, const void *properties );
    HRESULT (WINAPI *ConnectionBandWidthChange)( struct notify_sink *iface, const GUID *guid );
    HRESULT (WINAPI *ConnectionDeleted)( struct notify_sink *iface, const GUID *guid );
    HRESULT (WINAPI *ConnectionModified)( struct notify_sink *iface, const void *properties );
    HRESULT (WINAPI *ConnectionRenamed)( struct notify_sink *iface, const GUID *guid, const WCHAR *name );
    HRESULT (WINAPI *ConnectionStatusChange)( struct notify_sink *iface, const GUID *guid, NETCON_STATUS status );
    HRESULT (WINAPI *RefreshAll)( struct notify_sink *iface );
    HRESULT (WINAPI *ConnectionAddressChange)( struct notify_sink *iface, const GUID *guid );
};
struct notify_sink
{
    const struct notify_sink_vtbl *lpVtbl;
};

enum event_type { EVENT_RENAMED, EVENT_STATUS, EVENT_REFRESH_ALL, EVENT_ADDRESS, EVENT_MODIFIED };

struct event
{
    enum event_type type;
    GUID guid;
    NETCON_STATUS status;
    WCHAR name[256];
};

#define MAX_SINKS 16
#define WM_NETMAN_EVENT (WM_APP + 1)

static struct
{
    struct notify_sink *sink;
    HWND window;
} sinks[MAX_SINKS];
static CRITICAL_SECTION sinks_section;
static CRITICAL_SECTION_DEBUG sinks_section_debug =
{
    0, 0, &sinks_section,
    { &sinks_section_debug.ProcessLocksList, &sinks_section_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": sinks_section") }
};
static CRITICAL_SECTION sinks_section = { &sinks_section_debug, -1, 0, 0, 0, 0 };

static void notify_modified( struct notify_sink *sink, const GUID *guid );

static LRESULT CALLBACK event_window_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct event *event = (struct event *)lparam;
    struct notify_sink *sink;

    if (msg != WM_NETMAN_EVENT) return DefWindowProcW( hwnd, msg, wparam, lparam );
    EnterCriticalSection( &sinks_section );
    if ((sink = sinks[wparam].sink) && sinks[wparam].window == hwnd) sink->lpVtbl->AddRef( sink );
    else sink = NULL;
    LeaveCriticalSection( &sinks_section );
    if (sink)
    {
        TRACE( "sink %p event %u %s %u\n", sink, event->type, debugstr_guid(&event->guid), event->status );
        switch (event->type)
        {
        case EVENT_RENAMED: sink->lpVtbl->ConnectionRenamed( sink, &event->guid, event->name ); break;
        case EVENT_STATUS: sink->lpVtbl->ConnectionStatusChange( sink, &event->guid, event->status ); break;
        case EVENT_REFRESH_ALL: sink->lpVtbl->RefreshAll( sink ); break;
        case EVENT_ADDRESS: sink->lpVtbl->ConnectionAddressChange( sink, &event->guid ); break;
        case EVENT_MODIFIED: notify_modified( sink, &event->guid ); break;
        }
        sink->lpVtbl->Release( sink );
    }
    free( event );
    return 0;
}

/* this thread's window for the events of its sinks */
static HWND event_window( void )
{
    static const WCHAR class_name[] = L"__wine_netman_events";
    WNDCLASSW class = { 0 };
    HMODULE module;
    unsigned int i;

    for (i = 0; i < MAX_SINKS; i++)
        if (sinks[i].window && GetWindowThreadProcessId( sinks[i].window, NULL ) == GetCurrentThreadId())
            return sinks[i].window;
    GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                        (const WCHAR *)event_window_proc, &module );
    class.lpfnWndProc = event_window_proc;
    class.hInstance = module;
    class.lpszClassName = class_name;
    RegisterClassW( &class );
    return CreateWindowW( class_name, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, module, NULL );
}

static void post_event( enum event_type type, const GUID *guid, NETCON_STATUS status, const WCHAR *name )
{
    unsigned int i;

    EnterCriticalSection( &sinks_section );
    for (i = 0; i < MAX_SINKS; i++)
    {
        struct event *event;

        if (!sinks[i].sink || !(event = calloc( 1, sizeof(*event) ))) continue;
        event->type = type;
        if (guid) event->guid = *guid;
        event->status = status;
        if (name) lstrcpynW( event->name, name, ARRAY_SIZE(event->name) );
        if (!PostMessageW( sinks[i].window, WM_NETMAN_EVENT, i, (LPARAM)event )) free( event );
    }
    LeaveCriticalSection( &sinks_section );
}

/* What the watch compares: the adapters' interfaces, their links and their
 * first IPv4 addresses. */
#define MAX_WATCHED 32

struct watched
{
    GUID guid;
    BOOL up;
    ULONG address;
};

static unsigned int watched_interfaces( struct watched *list )
{
    IP_ADAPTER_ADDRESSES *addresses, *cursor;
    unsigned int count = 0;
    ULONG size = 0;
    WCHAR text[40];

    if (GetAdaptersAddresses( AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                              NULL, NULL, &size ) != ERROR_BUFFER_OVERFLOW) return 0;
    if (!(addresses = malloc( size ))) return 0;
    if (!GetAdaptersAddresses( AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
                               NULL, addresses, &size ))
    {
        for (cursor = addresses; cursor && count < MAX_WATCHED; cursor = cursor->Next)
        {
            if (cursor->IfType != IF_TYPE_ETHERNET_CSMACD && cursor->IfType != IF_TYPE_IEEE80211) continue;
            MultiByteToWideChar( CP_ACP, 0, cursor->AdapterName, -1, text, ARRAY_SIZE(text) );
            if (CLSIDFromString( text, &list[count].guid )) continue;
            list[count].up = cursor->OperStatus == IfOperStatusUp && media_connected( &list[count].guid );
            list[count].address = cursor->FirstUnicastAddress && cursor->FirstUnicastAddress->Address.lpSockaddr
                ? ((SOCKADDR_IN *)cursor->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr : 0;
            count++;
        }
    }
    free( addresses );
    return count;
}

static BOOL device_disabled( const GUID *guid );

static struct watched last_watched[MAX_WATCHED];
static unsigned int last_count;

/* Tell the sinks what changed since the last look. */
static void watch_changes( void )
{
    struct watched list[MAX_WATCHED];
    unsigned int count = watched_interfaces( list ), i, j;
    BOOL refresh = count != last_count;
    DWORD submedia;

    for (i = 0; i < count && !refresh; i++)
    {
        for (j = 0; j < last_count; j++) if (IsEqualGUID( &list[i].guid, &last_watched[j].guid )) break;
        if (j == last_count)
        {
            refresh = TRUE;
            break;
        }
        /* a link's change, as Windows XP's service tells it: the status, then the
         * addresses; Windows XP's folder takes a link that comes back after
         * the list's refresh */
        if (list[i].up != last_watched[j].up && !device_disabled( &list[i].guid ))
        {
            if (list[i].up) post_event( EVENT_REFRESH_ALL, NULL, 0, NULL );
            post_event( EVENT_STATUS, &list[i].guid, adapter_status( &list[i].guid, &submedia ), NULL );
        }
        if (list[i].up != last_watched[j].up || list[i].address != last_watched[j].address)
            post_event( EVENT_ADDRESS, &list[i].guid, 0, NULL );
    }
    if (refresh) post_event( EVENT_REFRESH_ALL, NULL, 0, NULL );
    memcpy( last_watched, list, count * sizeof(*list) );
    last_count = count;
}

static DWORD WINAPI watch_thread( void *arg )
{
    for (;;)
    {
        unsigned int i;

        Sleep( 2000 );
        EnterCriticalSection( &sinks_section );
        for (i = 0; i < MAX_SINKS && !sinks[i].sink; i++);
        if (i < MAX_SINKS) watch_changes();
        LeaveCriticalSection( &sinks_section );
    }
    return 0;
}

static HRESULT add_sink( IUnknown *unknown, DWORD *cookie )
{
    static LONG watching;
    struct notify_sink *sink;
    unsigned int i;
    HWND window;

    if (FAILED(IUnknown_QueryInterface( unknown, &IID_INetConnectionNotifySink, (void **)&sink )))
        return CONNECT_E_CANNOTCONNECT;
    EnterCriticalSection( &sinks_section );
    for (i = 0; i < MAX_SINKS && sinks[i].sink; i++);
    if (i < MAX_SINKS && (window = event_window()))
    {
        sinks[i].sink = sink;
        sinks[i].window = window;
        if (!last_count) last_count = watched_interfaces( last_watched );
    }
    else i = MAX_SINKS;
    LeaveCriticalSection( &sinks_section );
    if (i == MAX_SINKS)
    {
        sink->lpVtbl->Release( sink );
        return CONNECT_E_ADVISELIMIT;
    }
    if (!InterlockedExchange( &watching, 1 ))
    {
        HMODULE module;
        HANDLE thread;

        /* the watch outlives a FreeLibrary */
        GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (const WCHAR *)watch_thread, &module );
        if ((thread = CreateThread( NULL, 0, watch_thread, NULL, 0, NULL ))) CloseHandle( thread );
    }
    *cookie = i + 1;
    return S_OK;
}

static HRESULT remove_sink( DWORD cookie )
{
    struct notify_sink *sink;

    if (!cookie || cookie > MAX_SINKS) return CONNECT_E_NOCONNECTION;
    EnterCriticalSection( &sinks_section );
    sink = sinks[cookie - 1].sink;
    sinks[cookie - 1].sink = NULL;
    LeaveCriticalSection( &sinks_section );
    if (!sink) return CONNECT_E_NOCONNECTION;
    sink->lpVtbl->Release( sink );
    return S_OK;
}

/* The adapter's device, by the PnpInstanceID of its connection (which
 * setupapi writes); without enumerating the class, which asks the session's
 * settings helper for the adapters. */
static HDEVINFO open_device( const GUID *guid, SP_DEVINFO_DATA *data )
{
    WCHAR path[CONNECTION_PATH_LEN], instance[64];
    HDEVINFO set;
    HKEY key;

    connection_path( guid, path );
    if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key )) return INVALID_HANDLE_VALUE;
    query_string( key, L"PnpInstanceID", instance, ARRAY_SIZE(instance) );
    RegCloseKey( key );
    if (!instance[0]) return INVALID_HANDLE_VALUE;
    set = SetupDiCreateDeviceInfoList( &GUID_NET_CLASS, NULL );
    if (set == INVALID_HANDLE_VALUE) return set;
    data->cbSize = sizeof(*data);
    if (!SetupDiOpenDeviceInfoW( set, instance, NULL, 0, data ))
    {
        SetupDiDestroyDeviceInfoList( set );
        return INVALID_HANDLE_VALUE;
    }
    return set;
}

/* whether the adapter's device is disabled */
static BOOL device_disabled( const GUID *guid )
{
    SP_DEVINFO_DATA data;
    HDEVINFO set = open_device( guid, &data );
    DWORD flags = 0;

    if (set == INVALID_HANDLE_VALUE) return FALSE;
    if (!SetupDiGetDeviceRegistryPropertyW( set, &data, SPDRP_CONFIGFLAGS, NULL, (BYTE *)&flags,
                                            sizeof(flags), NULL )) flags = 0;
    SetupDiDestroyDeviceInfoList( set );
    return !!(flags & CONFIGFLAG_DISABLED);
}

/* Enabling or disabling a connection: Windows enables or disables the
 * adapter's device. Here the Linux interface's NetworkManager device connects
 * or disconnects (the session's settings helper, WIN4WINE_SETTINGS, "device"),
 * and the adapter's device keeps the state, which its connection's status
 * shows (NCS_DISCONNECTED for a disabled one). */
static HRESULT set_connection_enabled( const GUID *guid, BOOL enable )
{
    char helper[1024], name[3 * IF_MAX_STRING_SIZE + 1], *argv[5];
    MIB_IF_ROW2 row = { 0 };
    SP_DEVINFO_DATA data;
    HDEVINFO set;
    DWORD flags, len;
    NTSTATUS status;

    if (ConvertInterfaceGuidToLuid( guid, &row.InterfaceLuid ) || GetIfEntry2( &row )) return E_FAIL;
    if (!WideCharToMultiByte( CP_UTF8, 0, row.Alias, -1, name, sizeof(name), NULL, NULL )) return E_FAIL;
    len = GetEnvironmentVariableA( "WIN4WINE_SETTINGS", helper, sizeof(helper) );
    if (!len || len >= sizeof(helper)) return E_NOTIMPL;
    argv[0] = helper;
    argv[1] = (char *)"device";
    argv[2] = name;
    argv[3] = (char *)(enable ? "up" : "down");
    argv[4] = NULL;
    status = __wine_unix_spawnvp( argv, TRUE );
    TRACE( "%s %s: %#lx\n", debugstr_a(name), argv[3], status );
    if (status) return E_FAIL;

    if ((set = open_device( guid, &data )) != INVALID_HANDLE_VALUE)
    {
        if (!SetupDiGetDeviceRegistryPropertyW( set, &data, SPDRP_CONFIGFLAGS, NULL, (BYTE *)&flags,
                                                sizeof(flags), NULL )) flags = 0;
        if (enable) flags &= ~CONFIGFLAG_DISABLED;
        else flags |= CONFIGFLAG_DISABLED;
        SetupDiSetDeviceRegistryPropertyW( set, &data, SPDRP_CONFIGFLAGS, (BYTE *)&flags, sizeof(flags) );
        SetupDiDestroyDeviceInfoList( set );
    }
    /* as Windows' service tells the sinks (measured on Windows XP) */
    if (enable)
    {
        post_event( EVENT_REFRESH_ALL, guid, 0, NULL );
        post_event( EVENT_STATUS, guid, adapter_status( guid, &flags ), NULL );
        post_event( EVENT_ADDRESS, guid, 0, NULL );
    }
    else post_event( EVENT_STATUS, guid, NCS_DISCONNECTED, NULL );
    /* what the watch then sees is told already */
    EnterCriticalSection( &sinks_section );
    last_count = watched_interfaces( last_watched );
    LeaveCriticalSection( &sinks_section );
    return S_OK;
}

static HRESULT WINAPI lan_Connect( INetConnection *iface )
{
    struct lan_connection *This = impl_from_INetConnection( iface );

    TRACE( "(%p)\n", This );
    return set_connection_enabled( &This->guid, TRUE );
}

static HRESULT WINAPI lan_Disconnect( INetConnection *iface )
{
    struct lan_connection *This = impl_from_INetConnection( iface );

    TRACE( "(%p)\n", This );
    return set_connection_enabled( &This->guid, FALSE );
}

static HRESULT WINAPI lan_Delete( INetConnection *iface )
{
    FIXME( "(%p)\n", iface );
    return E_NOTIMPL;
}

static HRESULT WINAPI lan_Duplicate( INetConnection *iface, const WCHAR *name, INetConnection **connection )
{
    FIXME( "(%p %s)\n", iface, debugstr_w(name) );
    return E_NOTIMPL;
}

static HRESULT WINAPI lan_GetProperties( INetConnection *iface, NETCON_PROPERTIES **out )
{
    struct lan_connection *This = impl_from_INetConnection( iface );
    struct connection connection;
    NETCON_PROPERTIES *props;

    TRACE( "(%p)->(%p)\n", This, out );
    if (!out) return E_POINTER;
    *out = NULL;
    if (!find_connection( &This->guid, &connection ))
    {
        memset( &connection, 0, sizeof(connection) );
        connection.guid = This->guid;
        connection.status = NCS_HARDWARE_NOT_PRESENT;
    }
    if (!(props = CoTaskMemAlloc( sizeof(*props) ))) return E_OUTOFMEMORY;
    props->guidId = connection.guid;
    props->pszwName = co_strdup( connection.name );
    props->pszwDeviceName = co_strdup( connection.device );
    props->Status = connection.status;
    props->MediaType = NCM_LAN;
    props->dwCharacter = connection_characteristics( &connection.guid );
    props->clsidThisObject = CLSID_LanConnection;
    props->clsidUiObject = CLSID_LanConnectionUi;
    *out = props;
    return S_OK;
}

static HRESULT WINAPI lan_GetUiObjectClassId( INetConnection *iface, CLSID *clsid )
{
    TRACE( "(%p)->(%p)\n", iface, clsid );
    if (!clsid) return E_POINTER;
    *clsid = CLSID_LanConnectionUi;
    return S_OK;
}

/* the connection's name, Control\Network's Connection key of its adapter */
static HRESULT WINAPI lan_Rename( INetConnection *iface, const WCHAR *name )
{
    struct lan_connection *This = impl_from_INetConnection( iface );
    WCHAR path[CONNECTION_PATH_LEN];
    LSTATUS status;

    TRACE( "(%p)->(%s)\n", This, debugstr_w(name) );
    if (!name || !name[0]) return E_INVALIDARG;
    connection_path( &This->guid, path );
    status = RegSetKeyValueW( HKEY_LOCAL_MACHINE, path, L"Name", REG_SZ, name, (lstrlenW( name ) + 1) * sizeof(WCHAR) );
    if (!status) post_event( EVENT_RENAMED, &This->guid, 0, name );
    return HRESULT_FROM_WIN32( status );
}

static const INetConnectionVtbl lan_vtbl =
{
    lan_QueryInterface, lan_AddRef, lan_Release, lan_Connect, lan_Disconnect, lan_Delete, lan_Duplicate,
    lan_GetProperties, lan_GetUiObjectClassId, lan_Rename,
};

static HRESULT WINAPI lan_security_QueryInterface( IClientSecurity *iface, REFIID riid, void **ppv )
{
    struct lan_connection *This = CONTAINING_RECORD( iface, struct lan_connection, IClientSecurity_iface );
    return INetConnection_QueryInterface( &This->INetConnection_iface, riid, ppv );
}

static ULONG WINAPI lan_security_AddRef( IClientSecurity *iface )
{
    struct lan_connection *This = CONTAINING_RECORD( iface, struct lan_connection, IClientSecurity_iface );
    return INetConnection_AddRef( &This->INetConnection_iface );
}

static ULONG WINAPI lan_security_Release( IClientSecurity *iface )
{
    struct lan_connection *This = CONTAINING_RECORD( iface, struct lan_connection, IClientSecurity_iface );
    return INetConnection_Release( &This->INetConnection_iface );
}

static const IClientSecurityVtbl lan_security_vtbl =
{
    lan_security_QueryInterface, lan_security_AddRef, lan_security_Release,
    security_QueryBlanket, security_SetBlanket, security_CopyProxy,
};

/* IPersistNetConnection {FAEDCF59-...}: the connection's GUID, which the
 * folder keeps for an item and gives back to a new object of the class. */

static struct lan_connection *impl_from_persist( void *iface )
{
    return CONTAINING_RECORD( iface, struct lan_connection, IPersistNetConnection_iface );
}

static HRESULT WINAPI persist_QueryInterface( void *iface, REFIID riid, void **ppv )
{
    return INetConnection_QueryInterface( &impl_from_persist( iface )->INetConnection_iface, riid, ppv );
}

static ULONG WINAPI persist_AddRef( void *iface )
{
    return INetConnection_AddRef( &impl_from_persist( iface )->INetConnection_iface );
}

static ULONG WINAPI persist_Release( void *iface )
{
    return INetConnection_Release( &impl_from_persist( iface )->INetConnection_iface );
}

static HRESULT WINAPI persist_GetClassID( void *iface, CLSID *clsid )
{
    if (!clsid) return E_POINTER;
    *clsid = CLSID_LanConnection;
    return S_OK;
}

static HRESULT WINAPI persist_GetSizeMax( void *iface, ULONG *size )
{
    if (!size) return E_POINTER;
    *size = sizeof(GUID);
    return S_OK;
}

static HRESULT WINAPI persist_Load( void *iface, const BYTE *data, ULONG size )
{
    struct lan_connection *This = impl_from_persist( iface );

    TRACE( "(%p)->(%p %lu)\n", This, data, size );
    if (!data || size < sizeof(GUID)) return E_INVALIDARG;
    memcpy( &This->guid, data, sizeof(GUID) );
    return S_OK;
}

static HRESULT WINAPI persist_Save( void *iface, BYTE *data, ULONG size )
{
    struct lan_connection *This = impl_from_persist( iface );

    TRACE( "(%p)->(%p %lu)\n", This, data, size );
    if (!data) return E_POINTER;
    if (size < sizeof(GUID)) return E_INVALIDARG;
    memcpy( data, &This->guid, sizeof(GUID) );
    return S_OK;
}

static const void *persist_vtbl[] =
{
    persist_QueryInterface, persist_AddRef, persist_Release,
    persist_GetClassID, persist_GetSizeMax, persist_Load, persist_Save,
};

/* {FAEDCF6A-...}: its 3rd method gives NETCON_PROPERTIES_EX (measured on
 * Windows 7: CoTaskMemAlloc'ed, its strings BSTRs, its size 0). */

typedef struct
{
    DWORD dwSize;
    GUID guidId;
    BSTR bstrName;
    BSTR bstrDeviceName;
    NETCON_STATUS ncStatus;
    NETCON_MEDIATYPE ncMediaType;
    DWORD ncSubMediaType;
    DWORD dwCharacter;
    CLSID clsidThisObject;
    CLSID clsidUiObject;
    BSTR bstrPhoneOrHostAddress;
    BSTR bstrPersistData;
} NETCON_PROPERTIES_EX;

static struct lan_connection *impl_from_connection2( void *iface )
{
    return CONTAINING_RECORD( iface, struct lan_connection, INetConnection2_iface );
}

static HRESULT WINAPI connection2_QueryInterface( void *iface, REFIID riid, void **ppv )
{
    return INetConnection_QueryInterface( &impl_from_connection2( iface )->INetConnection_iface, riid, ppv );
}

static ULONG WINAPI connection2_AddRef( void *iface )
{
    return INetConnection_AddRef( &impl_from_connection2( iface )->INetConnection_iface );
}

static ULONG WINAPI connection2_Release( void *iface )
{
    return INetConnection_Release( &impl_from_connection2( iface )->INetConnection_iface );
}

static BOOL lan_connection_info( struct lan_connection *This, struct connection *connection )
{
    if (find_connection( &This->guid, connection )) return TRUE;
    memset( connection, 0, sizeof(*connection) );
    connection->guid = This->guid;
    connection->status = NCS_HARDWARE_NOT_PRESENT;
    connection->submedia = NCSM_LAN;
    return FALSE;
}

static HRESULT WINAPI connection2_GetPropertiesEx( void *iface, NETCON_PROPERTIES_EX **out )
{
    struct lan_connection *This = impl_from_connection2( iface );
    struct connection connection;
    NETCON_PROPERTIES_EX *props;

    TRACE( "(%p)->(%p)\n", This, out );
    if (!out) return E_POINTER;
    *out = NULL;
    lan_connection_info( This, &connection );
    if (!(props = CoTaskMemAlloc( sizeof(*props) ))) return E_OUTOFMEMORY;
    memset( props, 0, sizeof(*props) );
    props->guidId = connection.guid;
    props->bstrName = SysAllocString( connection.name );
    props->bstrDeviceName = SysAllocString( connection.device );
    props->ncStatus = connection.status;
    props->ncMediaType = NCM_LAN;
    props->ncSubMediaType = connection.submedia;
    props->dwCharacter = connection_characteristics( &connection.guid );
    props->clsidThisObject = CLSID_LanConnection;
    props->clsidUiObject = CLSID_LanConnectionUi;
    props->bstrPersistData = SysAllocStringByteLen( (const char *)&connection.guid, sizeof(GUID) );
    *out = props;
    return S_OK;
}

/* A changed connection's properties, as Windows XP's service gives them to
 * the sinks (measured: those of the 1st method of INetConnection2). */
static void notify_modified( struct notify_sink *sink, const GUID *guid )
{
    struct connection connection;
    NETCON_PROPERTIES_EX props = { 0 };

    if (!find_connection( guid, &connection )) return;
    if (win4wine_shell() == WIN4WINE_SHELL_WIN2K)
    {
        /* Windows 2000's sinks take INetConnection's NETCON_PROPERTIES,
         * as its tray reads the GUID and characteristics from them */
        NETCON_PROPERTIES old = { 0 };

        old.guidId = connection.guid;
        old.pszwName = connection.name;
        old.pszwDeviceName = connection.device;
        old.Status = connection.status;
        old.MediaType = NCM_LAN;
        old.dwCharacter = connection_characteristics( &connection.guid );
        old.clsidThisObject = CLSID_LanConnection;
        old.clsidUiObject = CLSID_LanConnectionUi;
        sink->lpVtbl->ConnectionModified( sink, &old );
        return;
    }
    props.guidId = connection.guid;
    props.bstrName = SysAllocString( connection.name );
    props.bstrDeviceName = SysAllocString( connection.device );
    props.ncStatus = connection.status;
    props.ncMediaType = NCM_LAN;
    props.ncSubMediaType = connection.submedia;
    props.dwCharacter = connection_characteristics( &connection.guid );
    props.clsidThisObject = CLSID_LanConnection;
    props.clsidUiObject = CLSID_LanConnectionUi;
    props.bstrPersistData = SysAllocStringByteLen( (const char *)&connection.guid, sizeof(GUID) );
    sink->lpVtbl->ConnectionModified( sink, &props );
    SysFreeString( props.bstrName );
    SysFreeString( props.bstrDeviceName );
    SysFreeString( props.bstrPersistData );
}

#define CONNECTION2_METHOD(n) static HRESULT WINAPI connection2_method##n( void *iface ) \
{ FIXME( "(%p) method %d\n", iface, n ); return E_NOTIMPL; }
CONNECTION2_METHOD(4) CONNECTION2_METHOD(5) CONNECTION2_METHOD(6) CONNECTION2_METHOD(7) CONNECTION2_METHOD(8)

/* {FAEDCF54-...} (INetLanConnection): its 3rd method takes a mask and gives
 * the adapter's description (CoTaskMemAlloc'ed) and its GUID (measured on
 * Windows 7 with the mask 0xff that the connection's Properties pass).
 *
 * XP's has a BOOL between them (measured on XP SP3): with the mask 0x2 it is
 * whether the connection shows an icon in the notification area, with
 * 0xf0010000 whether it tells of limited or no connectivity (both check
 * boxes of the connection's Properties, which sets them with the 4th
 * method); its Properties find the adapter by the GUID. */

typedef struct
{
    WCHAR *device;
    GUID guid;
} LANCON_INFO;

typedef struct
{
    WCHAR *device;
    BOOL flag;
    GUID guid;
} LANCON_INFO_XP;

static struct lan_connection *impl_from_lan( void *iface )
{
    return CONTAINING_RECORD( iface, struct lan_connection, INetLanConnection_iface );
}

static HRESULT WINAPI lan_info_QueryInterface( void *iface, REFIID riid, void **ppv )
{
    return INetConnection_QueryInterface( &impl_from_lan( iface )->INetConnection_iface, riid, ppv );
}

static ULONG WINAPI lan_info_AddRef( void *iface )
{
    return INetConnection_AddRef( &impl_from_lan( iface )->INetConnection_iface );
}

static ULONG WINAPI lan_info_Release( void *iface )
{
    return INetConnection_Release( &impl_from_lan( iface )->INetConnection_iface );
}

#define LCIF_ICON          0x2
#define LCIF_IP_CHECKING   0xf0010000

/* the Connection key's value of the XP flag the mask asks for, or NULL */
static const WCHAR *xp_flag_value( DWORD mask, DWORD *fallback )
{
    if (mask == LCIF_IP_CHECKING)
    {
        *fallback = TRUE;
        return L"IpCheckingEnabled";
    }
    *fallback = FALSE;
    return mask & LCIF_ICON ? L"ShowIcon" : NULL;
}

static HRESULT WINAPI lan_info_GetInfo( void *iface, DWORD mask, LANCON_INFO *info )
{
    struct lan_connection *This = impl_from_lan( iface );
    struct connection connection;
    WCHAR *device;

    TRACE( "(%p)->(%#lx %p)\n", This, mask, info );
    if (!info) return E_POINTER;
    lan_connection_info( This, &connection );
    if (xp_connections())
    {
        LANCON_INFO_XP *xp = (LANCON_INFO_XP *)info;
        WCHAR path[CONNECTION_PATH_LEN];
        DWORD value, size = sizeof(value);
        const WCHAR *name;

        memset( xp, 0, sizeof(*xp) );
        if (mask != LCIF_IP_CHECKING && !(xp->device = co_strdup( connection.device ))) return E_OUTOFMEMORY;
        if ((name = xp_flag_value( mask, &value )))
        {
            connection_path( &This->guid, path );
            RegGetValueW( HKEY_LOCAL_MACHINE, path, name, RRF_RT_REG_DWORD, NULL, &value, &size );
            xp->flag = !!value;
        }
        xp->guid = connection.guid;
        return S_OK;
    }
    if (!(device = co_strdup( connection.device ))) return E_OUTOFMEMORY;
    info->device = device;
    info->guid = connection.guid;
    return S_OK;
}

static HRESULT WINAPI lan_info_SetInfo( void *iface, DWORD mask, const LANCON_INFO *info )
{
    struct lan_connection *This = impl_from_lan( iface );
    WCHAR path[CONNECTION_PATH_LEN];
    const WCHAR *name;
    LSTATUS status;
    DWORD value;

    TRACE( "(%p)->(%#lx %p)\n", This, mask, info );
    if (!info) return E_POINTER;
    if (!xp_connections() || !(name = xp_flag_value( mask, &value ))) return S_OK;
    value = !!((const LANCON_INFO_XP *)info)->flag;
    connection_path( &This->guid, path );
    if ((status = RegSetKeyValueW( HKEY_LOCAL_MACHINE, path, name, REG_DWORD, &value, sizeof(value) )))
        return HRESULT_FROM_WIN32( status );
    /* as Windows XP's service tells the sinks */
    post_event( EVENT_MODIFIED, &This->guid, 0, NULL );
    return S_OK;
}

static HRESULT WINAPI lan_info_GetDeviceGuid( void *iface, GUID *guid )
{
    struct lan_connection *This = impl_from_lan( iface );

    TRACE( "(%p %p)\n", iface, guid );
    if (!guid) return E_POINTER;
    *guid = This->guid;
    return S_OK;
}

/* INetLanConnection */
static const void *lan_info_vtbl[] =
{
    lan_info_QueryInterface, lan_info_AddRef, lan_info_Release, lan_info_GetInfo,
    lan_info_SetInfo, lan_info_GetDeviceGuid,
};

static const void *connection2_vtbl[] =
{
    connection2_QueryInterface, connection2_AddRef, connection2_Release, connection2_GetPropertiesEx,
    connection2_method4, connection2_method5, connection2_method6, connection2_method7, connection2_method8,
};

static HRESULT create_lan_connection( const GUID *guid, REFIID riid, void **ppv )
{
    struct lan_connection *obj;
    HRESULT hr;

    if (!(obj = calloc( 1, sizeof(*obj) ))) return E_OUTOFMEMORY;
    obj->INetConnection_iface.lpVtbl = &lan_vtbl;
    obj->IClientSecurity_iface.lpVtbl = &lan_security_vtbl;
    obj->IPersistNetConnection_iface = persist_vtbl;
    obj->INetConnection2_iface = connection2_vtbl;
    obj->INetLanConnection_iface = lan_info_vtbl;
    obj->ref = 1;
    if (guid) obj->guid = *guid;
    hr = INetConnection_QueryInterface( &obj->INetConnection_iface, riid, ppv );
    INetConnection_Release( &obj->INetConnection_iface );
    return hr;
}

/* ---- IEnumNetConnection ------------------------------------------------- */

struct enum_connections
{
    IEnumNetConnection IEnumNetConnection_iface;
    LONG ref;
    struct connection *list;
    unsigned int count, next;
};

static struct enum_connections *impl_from_IEnumNetConnection( IEnumNetConnection *iface )
{
    return CONTAINING_RECORD( iface, struct enum_connections, IEnumNetConnection_iface );
}

static HRESULT create_enum( struct connection *list, unsigned int count, unsigned int next, IEnumNetConnection **out );

static HRESULT WINAPI enum_QueryInterface( IEnumNetConnection *iface, REFIID riid, void **ppv )
{
    struct enum_connections *This = impl_from_IEnumNetConnection( iface );

    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_IEnumNetConnection ))
    {
        *ppv = &This->IEnumNetConnection_iface;
        IEnumNetConnection_AddRef( iface );
        return S_OK;
    }
    if (query_static_security( riid, ppv )) return S_OK;
    FIXME( "interface %s\n", debugstr_guid(riid) );
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI enum_AddRef( IEnumNetConnection *iface )
{
    struct enum_connections *This = impl_from_IEnumNetConnection( iface );
    return InterlockedIncrement( &This->ref );
}

static ULONG WINAPI enum_Release( IEnumNetConnection *iface )
{
    struct enum_connections *This = impl_from_IEnumNetConnection( iface );
    ULONG ref = InterlockedDecrement( &This->ref );

    if (!ref)
    {
        free( This->list );
        free( This );
    }
    return ref;
}

static HRESULT WINAPI enum_Next( IEnumNetConnection *iface, ULONG count, INetConnection **items, ULONG *fetched )
{
    struct enum_connections *This = impl_from_IEnumNetConnection( iface );
    ULONG done = 0;

    TRACE( "(%p)->(%lu %p %p)\n", This, count, items, fetched );
    if (!items) return E_POINTER;
    while (done < count && This->next < This->count)
    {
        if (FAILED(create_lan_connection( &This->list[This->next].guid, &IID_INetConnection, (void **)&items[done] )))
            break;
        This->next++;
        done++;
    }
    if (fetched) *fetched = done;
    return done == count ? S_OK : S_FALSE;
}

static HRESULT WINAPI enum_Skip( IEnumNetConnection *iface, ULONG count )
{
    struct enum_connections *This = impl_from_IEnumNetConnection( iface );

    This->next = min( This->count, This->next + count );
    return This->next < This->count ? S_OK : S_FALSE;
}

static HRESULT WINAPI enum_Reset( IEnumNetConnection *iface )
{
    struct enum_connections *This = impl_from_IEnumNetConnection( iface );

    This->next = 0;
    return S_OK;
}

static HRESULT WINAPI enum_Clone( IEnumNetConnection *iface, IEnumNetConnection **out )
{
    struct enum_connections *This = impl_from_IEnumNetConnection( iface );
    struct connection *copy;

    if (!out) return E_POINTER;
    if (!(copy = malloc( max( 1, This->count ) * sizeof(*copy) ))) return E_OUTOFMEMORY;
    memcpy( copy, This->list, This->count * sizeof(*copy) );
    return create_enum( copy, This->count, This->next, out );
}

static const IEnumNetConnectionVtbl enum_vtbl =
{
    enum_QueryInterface, enum_AddRef, enum_Release, enum_Next, enum_Skip, enum_Reset, enum_Clone,
};

static HRESULT create_enum( struct connection *list, unsigned int count, unsigned int next, IEnumNetConnection **out )
{
    struct enum_connections *obj;

    if (!(obj = calloc( 1, sizeof(*obj) )))
    {
        free( list );
        return E_OUTOFMEMORY;
    }
    obj->IEnumNetConnection_iface.lpVtbl = &enum_vtbl;
    obj->ref = 1;
    obj->list = list;
    obj->count = count;
    obj->next = next;
    *out = &obj->IEnumNetConnection_iface;
    return S_OK;
}

/* ---- the connection managers -------------------------------------------- */

typedef struct IConnectionManager2 IConnectionManager2;

typedef struct
{
    HRESULT (WINAPI *QueryInterface)( IConnectionManager2 *, REFIID, void ** );
    ULONG (WINAPI *AddRef)( IConnectionManager2 * );
    ULONG (WINAPI *Release)( IConnectionManager2 * );
    HRESULT (WINAPI *EnumConnectionProperties)( IConnectionManager2 *, SAFEARRAY ** );
} IConnectionManager2Vtbl;

struct IConnectionManager2
{
    const IConnectionManager2Vtbl *lpVtbl;
};

struct manager
{
    INetConnectionManager INetConnectionManager_iface;
    IConnectionManager2 IConnectionManager2_iface;
    IClientSecurity IClientSecurity_iface;
    const void **creator_iface;
    LONG ref;
};

static struct manager *impl_from_INetConnectionManager( INetConnectionManager *iface )
{
    return CONTAINING_RECORD( iface, struct manager, INetConnectionManager_iface );
}

static struct manager *impl_from_IConnectionManager2( IConnectionManager2 *iface )
{
    return CONTAINING_RECORD( iface, struct manager, IConnectionManager2_iface );
}

/* ---- the connections' events: IConnectionPointContainer ---------------
 * Network Connections' folder and its status windows follow the
 * connections' changes through the manager's connection point: their sinks
 * are told about them. The sinks are this process's. */

static IConnectionPointContainer events_container;
static IConnectionPoint events_point;

static HRESULT WINAPI container_QueryInterface( IConnectionPointContainer *iface, REFIID riid, void **ppv )
{
    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_IConnectionPointContainer ))
    {
        *ppv = iface;
        return S_OK;
    }
    if (query_static_security( riid, ppv )) return S_OK;
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI container_AddRef( IConnectionPointContainer *iface )
{
    return 2;
}

static ULONG WINAPI container_Release( IConnectionPointContainer *iface )
{
    return 1;
}

static HRESULT WINAPI container_EnumConnectionPoints( IConnectionPointContainer *iface, IEnumConnectionPoints **out )
{
    FIXME( "(%p)\n", out );
    return E_NOTIMPL;
}

static HRESULT WINAPI container_FindConnectionPoint( IConnectionPointContainer *iface, REFIID riid,
                                                     IConnectionPoint **out )
{
    TRACE( "(%s %p)\n", debugstr_guid(riid), out );
    if (!out) return E_POINTER;
    if (!IsEqualIID( riid, &IID_INetConnectionNotifySink )) return CONNECT_E_NOCONNECTION;
    *out = &events_point;
    return S_OK;
}

static const IConnectionPointContainerVtbl container_vtbl =
{
    container_QueryInterface, container_AddRef, container_Release,
    container_EnumConnectionPoints, container_FindConnectionPoint,
};

static IConnectionPointContainer events_container = { &container_vtbl };

static HRESULT WINAPI point_QueryInterface( IConnectionPoint *iface, REFIID riid, void **ppv )
{
    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_IConnectionPoint ))
    {
        *ppv = iface;
        return S_OK;
    }
    if (query_static_security( riid, ppv )) return S_OK;
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI point_AddRef( IConnectionPoint *iface )
{
    return 2;
}

static ULONG WINAPI point_Release( IConnectionPoint *iface )
{
    return 1;
}

static HRESULT WINAPI point_GetConnectionInterface( IConnectionPoint *iface, IID *iid )
{
    *iid = IID_INetConnectionNotifySink;
    return S_OK;
}

static HRESULT WINAPI point_GetConnectionPointContainer( IConnectionPoint *iface, IConnectionPointContainer **out )
{
    *out = &events_container;
    return S_OK;
}

static HRESULT WINAPI point_Advise( IConnectionPoint *iface, IUnknown *unknown, DWORD *cookie )
{
    TRACE( "(%p %p)\n", unknown, cookie );
    if (!unknown || !cookie) return E_POINTER;
    return add_sink( unknown, cookie );
}

static HRESULT WINAPI point_Unadvise( IConnectionPoint *iface, DWORD cookie )
{
    TRACE( "(%lu)\n", cookie );
    return remove_sink( cookie );
}

static HRESULT WINAPI point_EnumConnections( IConnectionPoint *iface, IEnumConnections **out )
{
    FIXME( "(%p)\n", out );
    return E_NOTIMPL;
}

static const IConnectionPointVtbl point_vtbl =
{
    point_QueryInterface, point_AddRef, point_Release, point_GetConnectionInterface,
    point_GetConnectionPointContainer, point_Advise, point_Unadvise, point_EnumConnections,
};

static IConnectionPoint events_point = { &point_vtbl };

static HRESULT manager_query( struct manager *This, REFIID riid, void **ppv )
{
    TRACE( "(%p)->(%s %p)\n", This, debugstr_guid(riid), ppv );
    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_INetConnectionManager ))
        *ppv = &This->INetConnectionManager_iface;
    else if (IsEqualIID( riid, &IID_ConnectionManager2 ))
        *ppv = &This->IConnectionManager2_iface;
    else if (IsEqualIID( riid, &IID_IClientSecurity ))
        *ppv = &This->IClientSecurity_iface;
    else if (IsEqualIID( riid, &IID_ConnectionCreator ))
        *ppv = &This->creator_iface;
    else if (IsEqualIID( riid, &IID_IConnectionPointContainer ))
    {
        *ppv = &events_container;
        return S_OK;
    }
    else
    {
        FIXME( "interface %s\n", debugstr_guid(riid) );
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement( &This->ref );
    return S_OK;
}

static ULONG manager_release( struct manager *This )
{
    ULONG ref = InterlockedDecrement( &This->ref );
    if (!ref) free( This );
    return ref;
}

static HRESULT WINAPI manager_QueryInterface( INetConnectionManager *iface, REFIID riid, void **ppv )
{
    return manager_query( impl_from_INetConnectionManager( iface ), riid, ppv );
}

static ULONG WINAPI manager_AddRef( INetConnectionManager *iface )
{
    return InterlockedIncrement( &impl_from_INetConnectionManager( iface )->ref );
}

static ULONG WINAPI manager_Release( INetConnectionManager *iface )
{
    return manager_release( impl_from_INetConnectionManager( iface ) );
}

static HRESULT WINAPI manager_EnumConnections( INetConnectionManager *iface, NETCONMGR_ENUM_FLAGS flags,
                                               IEnumNetConnection **out )
{
    struct connection *list;
    unsigned int count;

    TRACE( "(%p)->(%#x %p)\n", iface, flags, out );
    if (!out) return E_POINTER;
    count = read_connections( &list );
    if (!list && !(list = malloc( sizeof(*list) ))) return E_OUTOFMEMORY;
    return create_enum( list, count, 0, out );
}

static const INetConnectionManagerVtbl manager_vtbl =
{
    manager_QueryInterface, manager_AddRef, manager_Release, manager_EnumConnections,
};

static HRESULT WINAPI manager2_QueryInterface( IConnectionManager2 *iface, REFIID riid, void **ppv )
{
    return manager_query( impl_from_IConnectionManager2( iface ), riid, ppv );
}

static ULONG WINAPI manager2_AddRef( IConnectionManager2 *iface )
{
    return InterlockedIncrement( &impl_from_IConnectionManager2( iface )->ref );
}

static ULONG WINAPI manager2_Release( IConnectionManager2 *iface )
{
    return manager_release( impl_from_IConnectionManager2( iface ) );
}

static HRESULT put_variant( SAFEARRAY *array, LONG index, VARIANT *value )
{
    HRESULT hr = SafeArrayPutElement( array, &index, value );
    VariantClear( value );
    return hr;
}

static HRESULT put_long( SAFEARRAY *array, LONG index, LONG value )
{
    VARIANT v;
    V_VT(&v) = VT_I4;
    V_I4(&v) = value;
    return put_variant( array, index, &v );
}

static HRESULT put_string( SAFEARRAY *array, LONG index, const WCHAR *value )
{
    VARIANT v;
    V_VT(&v) = VT_BSTR;
    if (!(V_BSTR(&v) = SysAllocString( value ))) return E_OUTOFMEMORY;
    return put_variant( array, index, &v );
}

static HRESULT put_guid( SAFEARRAY *array, LONG index, const GUID *value )
{
    WCHAR text[40];
    StringFromGUID2( value, text, ARRAY_SIZE(text) );
    return put_string( array, index, text );
}

/* A LAN connection's persisted data is its GUID's 16 bytes. */
static HRESULT put_persist( SAFEARRAY *array, LONG index, const GUID *guid )
{
    VARIANT v;
    V_VT(&v) = VT_BSTR;
    if (!(V_BSTR(&v) = SysAllocStringByteLen( (const char *)guid, sizeof(*guid) ))) return E_OUTOFMEMORY;
    return put_variant( array, index, &v );
}

/* A connection's properties as Windows 7's manager gives them: the fields of
 * NETCON_PROPERTIES_EX (its size as 0, as Windows 7 gives it), no phone
 * number or host address, and the persisted data, which Network Connections
 * gives back to the LAN connection's IPersistNetConnection::Load. */
static SAFEARRAY *connection_properties( const struct connection *connection )
{
    SAFEARRAY *array = SafeArrayCreateVector( VT_VARIANT, 0, 12 );

    if (!array) return NULL;
    if (FAILED(put_long( array, 0, 0 )) ||
        FAILED(put_guid( array, 1, &connection->guid )) ||
        FAILED(put_string( array, 2, connection->name )) ||
        FAILED(put_string( array, 3, connection->device )) ||
        FAILED(put_long( array, 4, connection->status )) ||
        FAILED(put_long( array, 5, NCM_LAN )) ||
        FAILED(put_long( array, 6, connection->submedia )) ||
        FAILED(put_long( array, 7, connection_characteristics( &connection->guid ) )) ||
        FAILED(put_guid( array, 8, &CLSID_LanConnection )) ||
        FAILED(put_guid( array, 9, &CLSID_LanConnectionUi )) ||
        FAILED(put_string( array, 10, L"" )) ||
        FAILED(put_persist( array, 11, &connection->guid )))
    {
        SafeArrayDestroy( array );
        return NULL;
    }
    return array;
}

/* Windows 7 gives S_FALSE and no array when there is no connection. */
static HRESULT WINAPI manager2_EnumConnectionProperties( IConnectionManager2 *iface, SAFEARRAY **out )
{
    struct connection *list;
    unsigned int count, i;
    SAFEARRAY *array;
    HRESULT hr = S_OK;

    TRACE( "(%p)->(%p)\n", iface, out );
    if (!out) return E_POINTER;
    *out = NULL;
    count = read_connections( &list );
    if (!count)
    {
        free( list );
        return S_FALSE;
    }
    if (!(array = SafeArrayCreateVector( VT_VARIANT, 0, count )))
    {
        free( list );
        return E_OUTOFMEMORY;
    }
    for (i = 0; i < count && SUCCEEDED(hr); i++)
    {
        VARIANT v;

        V_VT(&v) = VT_ARRAY | VT_VARIANT;
        if (!(V_ARRAY(&v) = connection_properties( &list[i] ))) hr = E_OUTOFMEMORY;
        else hr = put_variant( array, i, &v );
    }
    free( list );
    if (FAILED(hr))
    {
        SafeArrayDestroy( array );
        return hr;
    }
    *out = array;
    return S_OK;
}

static const IConnectionManager2Vtbl manager2_vtbl =
{
    manager2_QueryInterface, manager2_AddRef, manager2_Release, manager2_EnumConnectionProperties,
};

static HRESULT WINAPI manager_security_QueryInterface( IClientSecurity *iface, REFIID riid, void **ppv )
{
    return manager_query( CONTAINING_RECORD( iface, struct manager, IClientSecurity_iface ), riid, ppv );
}

static ULONG WINAPI manager_security_AddRef( IClientSecurity *iface )
{
    return InterlockedIncrement( &CONTAINING_RECORD( iface, struct manager, IClientSecurity_iface )->ref );
}

static ULONG WINAPI manager_security_Release( IClientSecurity *iface )
{
    return manager_release( CONTAINING_RECORD( iface, struct manager, IClientSecurity_iface ) );
}

static const IClientSecurityVtbl manager_security_vtbl =
{
    manager_security_QueryInterface, manager_security_AddRef, manager_security_Release,
    security_QueryBlanket, security_SetBlanket, security_CopyProxy,
};

/* The interface {FAEDCF71-31FE-11D1-AAD2-00805FC1270E} of Windows 7's
 * manager: Network Connections calls its first method with the class of a
 * connection (the properties' item 8) to create the connection, then loads
 * the connection's persisted data. Its other methods are not used here. */
static HRESULT WINAPI creator_QueryInterface( void *iface, REFIID riid, void **ppv )
{
    return manager_query( CONTAINING_RECORD( iface, struct manager, creator_iface ), riid, ppv );
}

static ULONG WINAPI creator_AddRef( void *iface )
{
    return InterlockedIncrement( &CONTAINING_RECORD( iface, struct manager, creator_iface )->ref );
}

static ULONG WINAPI creator_Release( void *iface )
{
    return manager_release( CONTAINING_RECORD( iface, struct manager, creator_iface ) );
}

static HRESULT WINAPI creator_CreateConnection( void *iface, const CLSID *clsid, void **out )
{
    TRACE( "(%p)->(%s %p)\n", iface, debugstr_guid(clsid), out );
    if (!clsid || !out) return E_POINTER;
    *out = NULL;
    if (IsEqualCLSID( clsid, &CLSID_LanConnection )) return create_lan_connection( NULL, &IID_IUnknown, out );
    FIXME( "class %s\n", debugstr_guid(clsid) );
    return REGDB_E_CLASSNOTREG;
}

#define CREATOR_METHOD(n) static HRESULT WINAPI creator_method##n( void *iface ) \
{ FIXME( "(%p) method %d\n", iface, n ); return E_NOTIMPL; }
CREATOR_METHOD(4) CREATOR_METHOD(5) CREATOR_METHOD(6) CREATOR_METHOD(7)

static const void *creator_vtbl[] =
{
    creator_QueryInterface, creator_AddRef, creator_Release, creator_CreateConnection,
    creator_method4, creator_method5, creator_method6, creator_method7,
};

static HRESULT create_manager( REFIID riid, void **ppv )
{
    struct manager *obj;
    HRESULT hr;

    if (!(obj = calloc( 1, sizeof(*obj) ))) return E_OUTOFMEMORY;
    obj->INetConnectionManager_iface.lpVtbl = &manager_vtbl;
    obj->IConnectionManager2_iface.lpVtbl = &manager2_vtbl;
    obj->IClientSecurity_iface.lpVtbl = &manager_security_vtbl;
    obj->creator_iface = creator_vtbl;
    obj->ref = 1;
    hr = manager_query( obj, riid, ppv );
    manager_release( obj );
    return hr;
}

/* ---- class factories ---------------------------------------------------- */

struct factory
{
    IClassFactory IClassFactory_iface;
    HRESULT (*create)( REFIID riid, void **ppv );
};

static HRESULT WINAPI factory_QueryInterface( IClassFactory *iface, REFIID riid, void **ppv )
{
    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_IClassFactory ))
    {
        *ppv = iface;
        return S_OK;
    }
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI factory_AddRef( IClassFactory *iface )
{
    return 2;
}

static ULONG WINAPI factory_Release( IClassFactory *iface )
{
    return 1;
}

static HRESULT WINAPI factory_CreateInstance( IClassFactory *iface, IUnknown *outer, REFIID riid, void **ppv )
{
    struct factory *This = CONTAINING_RECORD( iface, struct factory, IClassFactory_iface );

    TRACE( "(%p %s %p)\n", outer, debugstr_guid(riid), ppv );
    *ppv = NULL;
    if (outer) return CLASS_E_NOAGGREGATION;
    return This->create( riid, ppv );
}

static HRESULT WINAPI factory_LockServer( IClassFactory *iface, BOOL lock )
{
    return S_OK;
}

static const IClassFactoryVtbl factory_vtbl =
{
    factory_QueryInterface, factory_AddRef, factory_Release, factory_CreateInstance, factory_LockServer,
};

static HRESULT create_lan( REFIID riid, void **ppv )
{
    return create_lan_connection( NULL, riid, ppv );
}

/* ---- the connections' group policies: INetMachinePolicies -------------
 * Windows XP's Network Connections asks it whether the user may use a
 * connection's features (its status, properties, renaming), which Windows'
 * group policies can forbid. There are none here: everything is allowed. */

struct policies
{
    struct
    {
        const struct policies_vtbl *lpVtbl;
    } iface;
};

struct policies_vtbl
{
    HRESULT (WINAPI *QueryInterface)( void *iface, REFIID riid, void **ppv );
    ULONG (WINAPI *AddRef)( void *iface );
    ULONG (WINAPI *Release)( void *iface );
    HRESULT (WINAPI *VerifyPermission)( void *iface, DWORD permission, BOOL *allowed );
};

static struct policies policies;

static HRESULT WINAPI policies_QueryInterface( void *iface, REFIID riid, void **ppv )
{
    if (IsEqualIID( riid, &IID_IUnknown ) || IsEqualIID( riid, &IID_INetMachinePolicies ))
    {
        *ppv = iface;
        return S_OK;
    }
    TRACE( "no interface %s\n", debugstr_guid(riid) );
    *ppv = NULL;
    return E_NOINTERFACE;
}

static ULONG WINAPI policies_AddRef( void *iface )
{
    return 2;
}

static ULONG WINAPI policies_Release( void *iface )
{
    return 1;
}

static HRESULT WINAPI policies_VerifyPermission( void *iface, DWORD permission, BOOL *allowed )
{
    TRACE( "(%#lx %p)\n", permission, allowed );
    if (!allowed) return E_POINTER;
    *allowed = TRUE;
    return S_OK;
}

static const struct policies_vtbl policies_vtbl =
{
    policies_QueryInterface, policies_AddRef, policies_Release, policies_VerifyPermission,
};

static struct policies policies = { { &policies_vtbl } };

static HRESULT create_policies( REFIID riid, void **ppv )
{
    return policies_QueryInterface( &policies.iface, riid, ppv );
}

static struct factory manager_factory = { { &factory_vtbl }, create_manager };
static struct factory lan_factory = { { &factory_vtbl }, create_lan };
static struct factory policies_factory = { { &factory_vtbl }, create_policies };

HRESULT WINAPI DllGetClassObject( REFCLSID clsid, REFIID riid, void **ppv )
{
    TRACE( "(%s %s %p)\n", debugstr_guid(clsid), debugstr_guid(riid), ppv );
    if (IsEqualCLSID( clsid, &CLSID_ConnectionManager ) || IsEqualCLSID( clsid, &CLSID_ConnectionManager2 ))
        return IClassFactory_QueryInterface( &manager_factory.IClassFactory_iface, riid, ppv );
    if (IsEqualCLSID( clsid, &CLSID_LanConnection ))
        return IClassFactory_QueryInterface( &lan_factory.IClassFactory_iface, riid, ppv );
    if (IsEqualCLSID( clsid, &CLSID_NetGroupPolicies ))
        return IClassFactory_QueryInterface( &policies_factory.IClassFactory_iface, riid, ppv );
    FIXME( "class %s\n", debugstr_guid(clsid) );
    *ppv = NULL;
    return CLASS_E_CLASSNOTAVAILABLE;
}

HRESULT WINAPI DllCanUnloadNow( void )
{
    return S_FALSE;
}
