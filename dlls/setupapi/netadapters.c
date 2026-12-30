/*
 * win4wine: the Linux network interfaces as Windows' network adapters
 *
 * ReactOS's Network Connections (its netshell.dll and netcfgx.dll, from the
 * user's ReactOS files) and Windows 7's (netshell.dll through the connection
 * manager, netman, and Windows 7's netcfgx.dll and tcpipcfg.dll) list the
 * devices of the network adapters' class, which Windows' class installer
 * sets up when it installs an adapter:
 *
 *   Enum\Root\NET\NNNN            the device: its class and driver key
 *   Control\Class\{4D36E972-...}\NNNN
 *                                 its driver key: NetCfgInstanceId, the
 *                                 adapter's GUID, which GetAdaptersInfo names
 *   Control\Network\{4D36E972-...}\{GUID}\Connection
 *                                 the connection's name
 *   Services\Tcpip\Parameters\Interfaces\{GUID}
 *                                 TCP/IP's settings for the adapter, which
 *                                 Internet Protocol (TCP/IP) Properties read
 *                                 and write
 *
 * Windows XP's Network Connections (its netshell.dll, from the user's XP
 * files, through netman) lists them as Windows 7's does.
 *
 * Wine has no such devices. In the XP, ReactOS and Windows 7 shells' sessions,
 * enumerating the class writes them for the Linux system's Ethernet and
 * wireless interfaces, with their NetworkManager profiles' TCP/IP settings,
 * as the session's settings helper gives them (WIN4WINE_SETTINGS,
 * "adapters"); a device whose interface is gone is removed, its connection
 * keeps its name. TCP/IP's settings that a program changes then go to the
 * profile ("ipv4-set"): a thread waits for changes to them, as Windows' TCP/IP
 * takes its settings from there.
 *
 * XP's and Windows 7's netcfgx.dll also want what the adapter's driver
 * installation writes to the driver key (its interface type, media and
 * binding interfaces) and keep the network components and their bindings in
 * Control\Network's Config, which they build from the components' keys when
 * there is none: when an adapter comes or goes, Config is removed.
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

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "winternl.h"
#include "winnls.h"
#include "winsock2.h"
#include "iphlpapi.h"
#include "setupapi.h"
#include "regstr.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

#include "setupapi_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(setupapi);

#define NET_CLASS     L"{4D36E972-E325-11CE-BFC1-08002BE10318}"
#define ENUM_KEY      L"System\\CurrentControlSet\\Enum\\Root\\NET"
#define CLASS_KEY     L"System\\CurrentControlSet\\Control\\Class\\" NET_CLASS
#define NETWORK_KEY   L"System\\CurrentControlSet\\Control\\Network\\" NET_CLASS
#define INTERFACES    L"System\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces"

#define MAX_ADAPTERS  16
#define MAX_VALUES    8
#define NCF_PHYSICAL  0x04
#define NCF_HAS_UI    0x80

struct adapter
{
    DWORD index;
    WCHAR guid[40];
    char  name[64];
    WCHAR model[256];
    char  uuid[64];              /* its NetworkManager profile, or "" */
    BOOL  manual;
    char  address[MAX_VALUES][20];   /* a.b.c.d/prefix */
    char  gateway[MAX_VALUES][24];   /* a.b.c.d or a.b.c.d/metric */
    char  dns[MAX_VALUES][16];
    char  search[MAX_VALUES][128];
    int   addresses, gateways, servers, suffixes, metric;
    BOOL  dns_auto;
    BOOL  wireless;
    BOOL  active;                /* its profile is active */
    WCHAR written[1024];         /* TCP/IP's settings as last written or sent */
};

static struct adapter adapters[MAX_ADAPTERS];
static unsigned int adapter_count;
static CRITICAL_SECTION section;
static CRITICAL_SECTION_DEBUG section_debug =
{
    0, 0, &section,
    { &section_debug.ProcessLocksList, &section_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": section") }
};
static CRITICAL_SECTION section = { &section_debug, -1, 0, 0, 0, 0 };
static LONG watching;

static BOOL settings_helper( char *helper, DWORD size )
{
    DWORD len = GetEnvironmentVariableA( "WIN4WINE_SETTINGS", helper, size );
    return len && len < size;
}

static int run_helper( char **args )
{
    char helper[1024], *argv[64];
    unsigned int i;

    if (!settings_helper( helper, sizeof(helper) )) return -1;
    argv[0] = helper;
    for (i = 0; args[i] && i < ARRAY_SIZE(argv) - 2; i++) argv[i + 1] = args[i];
    argv[i + 1] = NULL;
    return __wine_unix_spawnvp( argv, TRUE );
}

static void set_string( HKEY key, const WCHAR *name, const WCHAR *value )
{
    RegSetValueExW( key, name, 0, REG_SZ, (const BYTE *)value, (wcslen( value ) + 1) * sizeof(WCHAR) );
}

static void set_dword( HKEY key, const WCHAR *name, DWORD value )
{
    RegSetValueExW( key, name, 0, REG_DWORD, (const BYTE *)&value, sizeof(value) );
}

/* A REG_MULTI_SZ of COUNT strings of LEN chars each, from STRINGS. */
static void set_multi( HKEY key, const WCHAR *name, const char *strings, int count, int len )
{
    WCHAR buffer[MAX_VALUES * 130 + 2], *end = buffer;
    int i;

    for (i = 0; i < count; i++)
        end += MultiByteToWideChar( CP_UTF8, 0, strings + i * len, -1, end, 130 );
    *end++ = 0;
    if (end - buffer == 1) *end++ = 0;
    RegSetValueExW( key, name, 0, REG_MULTI_SZ, (const BYTE *)buffer, (end - buffer) * sizeof(WCHAR) );
}

static void to_wide( const char *text, WCHAR *buffer, int size )
{
    if (!MultiByteToWideChar( CP_UTF8, 0, text, -1, buffer, size )) buffer[0] = 0;
}

/* The settings helper's blocks: KEY=VALUE lines, a block an interface. */
/* The adapters, or -1 when the settings helper did not give them: the devices
 * then stay as they are. */
static int read_adapters( struct adapter *list )
{
    WCHAR dir[MAX_PATH], name[MAX_PATH];
    char line[512], *unix_name, *args[3];
    struct adapter *adapter = NULL;
    int count = -1;
    FILE *file;
    int status;

    if (!GetSystemWindowsDirectoryW( dir, MAX_PATH - 6 )) return -1;
    lstrcatW( dir, L"\\Temp" );
    CreateDirectoryW( dir, NULL );
    if (!GetTempFileNameW( dir, L"net", 0, name )) return -1;
    if (!(unix_name = wine_get_unix_file_name( name )))
    {
        DeleteFileW( name );
        return -1;
    }
    args[0] = (char *)"adapters";
    args[1] = unix_name;
    args[2] = NULL;
    status = run_helper( args );
    HeapFree( GetProcessHeap(), 0, unix_name );
    if (status) WARN( "settings helper failed: %d\n", status );
    else if ((file = _wfopen( name, L"r" )))
    {
        count = 0;
        while (fgets( line, sizeof(line), file ))
        {
            char *value;

            line[strcspn( line, "\r\n" )] = 0;
            if (!line[0])
            {
                adapter = NULL;
                continue;
            }
            if (!(value = strchr( line, '=' ))) continue;
            *value++ = 0;
            if (!strcmp( line, "index" ))
            {
                if (count == MAX_ADAPTERS) break;
                adapter = &list[count++];
                memset( adapter, 0, sizeof(*adapter) );
                adapter->index = atoi( value );
                adapter->metric = -1;
                adapter->dns_auto = TRUE;
                continue;
            }
            if (!adapter) continue;
            if (!strcmp( line, "name" )) lstrcpynA( adapter->name, value, sizeof(adapter->name) );
            else if (!strcmp( line, "model" )) to_wide( value, adapter->model, ARRAY_SIZE(adapter->model) );
            else if (!strcmp( line, "uuid" )) lstrcpynA( adapter->uuid, value, sizeof(adapter->uuid) );
            else if (!strcmp( line, "method" )) adapter->manual = !strcmp( value, "manual" );
            else if (!strcmp( line, "address" ) && adapter->addresses < MAX_VALUES)
                lstrcpynA( adapter->address[adapter->addresses++], value, sizeof(adapter->address[0]) );
            else if (!strcmp( line, "gateway" ) && adapter->gateways < MAX_VALUES)
                lstrcpynA( adapter->gateway[adapter->gateways++], value, sizeof(adapter->gateway[0]) );
            else if (!strcmp( line, "dns" ) && adapter->servers < MAX_VALUES)
                lstrcpynA( adapter->dns[adapter->servers++], value, sizeof(adapter->dns[0]) );
            else if (!strcmp( line, "search" ) && adapter->suffixes < MAX_VALUES)
                lstrcpynA( adapter->search[adapter->suffixes++], value, sizeof(adapter->search[0]) );
            else if (!strcmp( line, "dns-auto" )) adapter->dns_auto = atoi( value );
            else if (!strcmp( line, "metric" )) adapter->metric = atoi( value );
            else if (!strcmp( line, "wireless" )) adapter->wireless = atoi( value );
            else if (!strcmp( line, "active" )) adapter->active = atoi( value );
        }
        fclose( file );
    }
    DeleteFileW( name );
    return count;
}

/* The adapters' GUIDs, by their interfaces' index (Wine's and Linux's). */
static void match_guids( struct adapter *list, unsigned int count )
{
    IP_ADAPTER_INFO *info = NULL, *cursor;
    ULONG size = 0;
    unsigned int i;

    if (GetAdaptersInfo( NULL, &size ) != ERROR_BUFFER_OVERFLOW) return;
    if (!(info = malloc( size ))) return;
    if (!GetAdaptersInfo( info, &size ))
    {
        for (cursor = info; cursor; cursor = cursor->Next)
            for (i = 0; i < count; i++)
                if (list[i].index == cursor->Index)
                {
                    to_wide( cursor->AdapterName, list[i].guid, ARRAY_SIZE(list[i].guid) );
                    if (!list[i].model[0]) to_wide( cursor->Description, list[i].model, ARRAY_SIZE(list[i].model) );
                }
    }
    free( info );
}

/* "a.b.c.d/prefix" -> its address and its mask, dotted. */
static void split_address( const char *text, char *address, char *mask )
{
    const char *slash = strchr( text, '/' );
    int prefix = slash ? atoi( slash + 1 ) : 32;
    ULONG bits = prefix <= 0 ? 0 : prefix >= 32 ? 0xffffffff : ~0u << (32 - prefix);

    lstrcpynA( address, text, slash ? min( (int)(slash - text) + 1, 16 ) : 16 );
    sprintf( mask, "%lu.%lu.%lu.%lu", bits >> 24, (bits >> 16) & 0xff, (bits >> 8) & 0xff, bits & 0xff );
}

static int mask_prefix( const char *mask )
{
    unsigned int a = 0, b = 0, c = 0, d = 0, prefix = 0;
    ULONG bits;

    sscanf( mask, "%u.%u.%u.%u", &a, &b, &c, &d );
    for (bits = (a << 24) | (b << 16) | (c << 8) | d; bits & 0x80000000; bits <<= 1) prefix++;
    return prefix;
}

/* TCP/IP's settings for the adapter, as one string to compare. */
static void read_settings( const WCHAR *guid, WCHAR *text, DWORD size )
{
    static const WCHAR *names[] = {L"EnableDHCP", L"IPAddress", L"SubnetMask", L"DefaultGateway",
                                   L"DefaultGatewayMetric", L"NameServer", L"Domain", L"InterfaceMetric"};
    WCHAR path[128], data[512];
    unsigned int i, len = 0;
    DWORD type, bytes, j;
    HKEY key;

    text[0] = 0;
    swprintf( path, ARRAY_SIZE(path), L"%s\\%s", INTERFACES, guid );
    if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &key )) return;
    for (i = 0; i < ARRAY_SIZE(names); i++)
    {
        bytes = sizeof(data) - sizeof(WCHAR) * 2;
        memset( data, 0, sizeof(data) );
        if (RegQueryValueExW( key, names[i], NULL, &type, (BYTE *)data, &bytes )) type = REG_NONE;
        if (type == REG_DWORD) swprintf( data, ARRAY_SIZE(data), L"%lu", *(DWORD *)data );
        else if (type == REG_MULTI_SZ)
        {
            for (j = 0; j + 1 < bytes / sizeof(WCHAR); j++) if (!data[j]) data[j] = ' ';
        }
        else if (type != REG_SZ) data[0] = 0;
        len += swprintf( text + len, size - len, L"%s=%s;", names[i], data );
        if (len >= size) break;
    }
    RegCloseKey( key );
}

/* The adapter's TCP/IP settings from its profile, where Windows has them. */
static void write_settings( struct adapter *adapter )
{
    char ips[MAX_VALUES][20], masks[MAX_VALUES][20], gateways[MAX_VALUES][20], metrics[MAX_VALUES][8];
    WCHAR path[128], text[MAX_VALUES * 16 + 1], domain[128];
    int i, ip_count = 0, gateway_count = 0;
    HKEY key;

    swprintf( path, ARRAY_SIZE(path), L"%s\\%s", INTERFACES, adapter->guid );
    if (RegCreateKeyExW( HKEY_LOCAL_MACHINE, path, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL )) return;
    set_dword( key, L"EnableDHCP", !adapter->manual );
    if (adapter->manual)
    {
        for (i = 0; i < adapter->addresses; i++, ip_count++)
            split_address( adapter->address[i], ips[i], masks[i] );
        for (i = 0; i < adapter->gateways; i++, gateway_count++)
        {
            const char *slash = strchr( adapter->gateway[i], '/' );

            lstrcpynA( gateways[i], adapter->gateway[i], slash ? min( (int)(slash - adapter->gateway[i]) + 1, 16 ) : 16 );
            sprintf( metrics[i], "%d", slash ? atoi( slash + 1 ) : 0 );
        }
    }
    else
    {
        strcpy( ips[0], "0.0.0.0" );
        strcpy( masks[0], "0.0.0.0" );
        ip_count = 1;
    }
    set_multi( key, L"IPAddress", ips[0], ip_count, sizeof(ips[0]) );
    set_multi( key, L"SubnetMask", masks[0], ip_count, sizeof(masks[0]) );
    set_multi( key, L"DefaultGateway", gateways[0], gateway_count, sizeof(gateways[0]) );
    set_multi( key, L"DefaultGatewayMetric", metrics[0], gateway_count, sizeof(metrics[0]) );
    /* the servers that the profile adds to DHCP's are not "the following" ones */
    text[0] = 0;
    if (!adapter->dns_auto || adapter->manual)
        for (i = 0; i < adapter->servers; i++)
        {
            if (i) lstrcatW( text, L"," );
            to_wide( adapter->dns[i], text + lstrlenW( text ), 17 );
        }
    set_string( key, L"NameServer", text );
    domain[0] = 0;
    if (adapter->suffixes) to_wide( adapter->search[0], domain, ARRAY_SIZE(domain) );
    set_string( key, L"Domain", domain );
    set_dword( key, L"InterfaceMetric", adapter->metric < 0 ? 0 : adapter->metric );
    RegCloseKey( key );
}

static BOOL query_multi( HKEY key, const WCHAR *name, WCHAR *data, DWORD size )
{
    DWORD bytes = (size - 2) * sizeof(WCHAR), type;

    memset( data, 0, size * sizeof(WCHAR) );
    if (RegQueryValueExW( key, name, NULL, &type, (BYTE *)data, &bytes )) return FALSE;
    if (type == REG_SZ)  /* a list apart by commas or spaces, as NameServer */
    {
        WCHAR *p;
        for (p = data; *p; p++) if (*p == ',' || *p == ' ') *p = 0;
    }
    return type == REG_SZ || type == REG_MULTI_SZ;
}

/* The next string of a REG_MULTI_SZ (empty ones skipped), or NULL. */
static const WCHAR *next_string( const WCHAR *data, const WCHAR *end, const WCHAR **cursor )
{
    while (*cursor < end && !**cursor) (*cursor)++;
    if (*cursor >= end) return NULL;
    data = *cursor;
    *cursor += lstrlenW( data ) + 1;
    return data;
}

/* Send the adapter's changed TCP/IP settings to its profile. */
static void send_settings( struct adapter *adapter, const WCHAR *current )
{
    WCHAR path[128], ips[512], masks[512], gateways[512], metrics[256], servers[256], domain[128];
    const WCHAR *ip, *mask, *gateway, *metric, *server, *cursor, *mask_cursor, *metric_cursor;
    char storage[64][160], *args[64];
    unsigned int count = 0, i;
    DWORD dhcp = 1, value, size;
    BOOL dns_changed;
    int status;
    HKEY key;

#define ARG(...) do { if (count < ARRAY_SIZE(storage) - 1) { \
        snprintf( storage[count], sizeof(storage[0]), __VA_ARGS__ ); args[count] = storage[count]; count++; } } while (0)

    swprintf( path, ARRAY_SIZE(path), L"%s\\%s", INTERFACES, adapter->guid );
    if (RegOpenKeyExW( HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &key )) return;
    size = sizeof(dhcp);
    RegQueryValueExW( key, L"EnableDHCP", NULL, NULL, (BYTE *)&dhcp, &size );
    query_multi( key, L"IPAddress", ips, ARRAY_SIZE(ips) );
    query_multi( key, L"SubnetMask", masks, ARRAY_SIZE(masks) );
    query_multi( key, L"DefaultGateway", gateways, ARRAY_SIZE(gateways) );
    query_multi( key, L"DefaultGatewayMetric", metrics, ARRAY_SIZE(metrics) );
    query_multi( key, L"NameServer", servers, ARRAY_SIZE(servers) );
    domain[0] = 0;
    size = sizeof(domain) - sizeof(WCHAR);
    RegQueryValueExW( key, L"Domain", NULL, NULL, (BYTE *)domain, &size );
    value = 0;
    size = sizeof(value);
    RegQueryValueExW( key, L"InterfaceMetric", NULL, NULL, (BYTE *)&value, &size );
    RegCloseKey( key );

    ARG( "ipv4-set" );
    ARG( "%s", adapter->uuid );
    ARG( "method=%s", dhcp ? "auto" : "manual" );
    if (!dhcp)
    {
        cursor = ips;
        mask_cursor = masks;
        while ((ip = next_string( ips, ips + ARRAY_SIZE(ips), &cursor )))
        {
            char a[20], m[20];

            mask = next_string( masks, masks + ARRAY_SIZE(masks), &mask_cursor );
            WideCharToMultiByte( CP_UTF8, 0, ip, -1, a, sizeof(a), NULL, NULL );
            WideCharToMultiByte( CP_UTF8, 0, mask ? mask : L"255.255.255.0", -1, m, sizeof(m), NULL, NULL );
            if (strcmp( a, "0.0.0.0" )) ARG( "address=%s/%d", a, mask_prefix( m ) );
        }
        cursor = gateways;
        metric_cursor = metrics;
        while ((gateway = next_string( gateways, gateways + ARRAY_SIZE(gateways), &cursor )))
        {
            char g[20];
            int number;

            metric = next_string( metrics, metrics + ARRAY_SIZE(metrics), &metric_cursor );
            number = metric ? wcstol( metric, NULL, 10 ) : 0;
            WideCharToMultiByte( CP_UTF8, 0, gateway, -1, g, sizeof(g), NULL, NULL );
            if (number > 0 && number < 10000) ARG( "gateway=%s/%d", g, number );
            else ARG( "gateway=%s", g );
        }
    }
    /* the name servers and the suffix as the profile has them, unless they changed */
    dns_changed = !wcsstr( adapter->written, L"NameServer=" ) ||
                  wcsncmp( wcsstr( current, L"NameServer=" ), wcsstr( adapter->written, L"NameServer=" ),
                           wcscspn( wcsstr( current, L"NameServer=" ), L";" ) + 1 );
    if (dns_changed)
    {
        BOOL any = FALSE;

        cursor = servers;
        while ((server = next_string( servers, servers + ARRAY_SIZE(servers), &cursor )))
        {
            char d[20];

            WideCharToMultiByte( CP_UTF8, 0, server, -1, d, sizeof(d), NULL, NULL );
            ARG( "dns=%s", d );
            any = TRUE;
        }
        ARG( "dns-auto=%d", !any );
    }
    else
    {
        for (i = 0; i < adapter->servers; i++) ARG( "dns=%s", adapter->dns[i] );
        ARG( "dns-auto=%d", adapter->dns_auto );
    }
    if (domain[0])
    {
        char d[256];

        WideCharToMultiByte( CP_UTF8, 0, domain, -1, d, sizeof(d), NULL, NULL );
        ARG( "search=%s", d );
    }
    for (i = 1; i < adapter->suffixes; i++) ARG( "search=%s", adapter->search[i] );
    ARG( "metric=%d", value ? (int)value : -1 );
    args[count] = NULL;
#undef ARG

    TRACE( "%s: %s\n", debugstr_w(adapter->guid), debugstr_w(current) );
    if ((status = run_helper( args ))) WARN( "settings helper failed: %d\n", status );
}

/* TCP/IP's settings that a program changed go to the profiles. */
static void send_changes(void)
{
    WCHAR current[1024];
    unsigned int i;

    EnterCriticalSection( &section );
    for (i = 0; i < adapter_count; i++)
    {
        read_settings( adapters[i].guid, current, ARRAY_SIZE(current) );
        if (!wcscmp( current, adapters[i].written )) continue;
        if (adapters[i].uuid[0]) send_settings( &adapters[i], current );
        else WARN( "%s (%s) has no NetworkManager profile\n", debugstr_w(adapters[i].guid), adapters[i].name );
        lstrcpynW( adapters[i].written, current, ARRAY_SIZE(current) );
    }
    LeaveCriticalSection( &section );
}

static DWORD WINAPI watch_settings( void *arg )
{
    HANDLE event = CreateEventW( NULL, FALSE, FALSE, NULL );
    HKEY key;

    if (!event || RegCreateKeyExW( HKEY_LOCAL_MACHINE, INTERFACES, 0, NULL, 0, KEY_NOTIFY, NULL, &key, NULL ))
        return 0;
    for (;;)
    {
        if (RegNotifyChangeKeyValue( key, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, event, TRUE ))
            break;
        WaitForSingleObject( event, INFINITE );
        /* a program writes the settings one after another */
        do RegNotifyChangeKeyValue( key, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET, event, TRUE );
        while (WaitForSingleObject( event, 1000 ) == WAIT_OBJECT_0);

        send_changes();
    }
    RegCloseKey( key );
    return 0;
}

/* The connection's name for a new adapter, as ReactOS's netcfgx.dll names it
 * (its string 8000, numbered from the second) or, in the XP and Windows 7
 * shells, as Windows does: "Local Area Connection" or "Wireless Network
 * Connection" (netshell.dll's strings 1811 and 1813 in both), numbered from
 * the second of each. */
static void connection_name( HKEY network, const struct adapter *adapter, WCHAR *name, DWORD size )
{
    WCHAR base[64] = L"Network Connection", text[64], sub[40], other[96];
    BOOL win7 = win4wine_shell() != WIN4WINE_SHELL_REACTOS;
    DWORD subkeys = 0, len, i, used = 0;
    HMODULE module;
    HKEY key;

    if (win7) lstrcpyW( base, adapter->wireless ? L"Wireless Network Connection" : L"Local Area Connection" );
    /* Windows 2000's netshell.dll has its "Local Area Connection" as string
     * 16022, and no name of its own for a wireless one. */
    if (win4wine_shell() == WIN4WINE_SHELL_WIN2K) lstrcpyW( base, L"Local Area Connection" );
    if ((module = LoadLibraryExW( win7 ? L"netshell.dll" : L"netcfgx.dll", NULL, LOAD_LIBRARY_AS_DATAFILE )))
    {
        UINT id = win7 ? (adapter->wireless ? 1813 : 1811) : 8000;

        if (win4wine_shell() == WIN4WINE_SHELL_WIN2K) id = 16022;
        if (LoadStringW( module, id, text, ARRAY_SIZE(text) )) lstrcpyW( base, text );
        FreeLibrary( module );
    }
    if (!win7)
    {
        RegQueryInfoKeyW( network, NULL, NULL, NULL, &subkeys, NULL, NULL, NULL, NULL, NULL, NULL, NULL );
        if (subkeys) swprintf( name, size, L"%s %lu", base, subkeys + 1 );
        else lstrcpynW( name, base, size );
        return;
    }
    /* the first free of "base", "base 2", "base 3"... */
    for (i = 0; len = ARRAY_SIZE(sub), !RegEnumKeyExW( network, i, sub, &len, NULL, NULL, NULL, NULL ); i++)
    {
        DWORD n, bytes = sizeof(other);
        size_t base_len = wcslen( base );

        swprintf( text, ARRAY_SIZE(text), L"%s\\Connection", sub );
        if (RegOpenKeyExW( network, text, 0, KEY_QUERY_VALUE, &key )) continue;
        if (!RegQueryValueExW( key, L"Name", NULL, NULL, (BYTE *)other, &bytes ) && !wcsncmp( other, base, base_len ))
        {
            if (!other[base_len]) used |= 1;
            else if (other[base_len] == ' ' && (n = wcstoul( other + base_len + 1, NULL, 10 )) >= 2 && n < 32)
                used |= 1u << (n - 1);
        }
        RegCloseKey( key );
    }
    for (i = 0; i < 32 && (used & (1u << i)); i++) ;
    if (!i) lstrcpynW( name, base, size );
    else swprintf( name, size, L"%s %lu", base, i + 1 );
}

/* The driver key's number of the adapter GUID, or of a free one. */
static int driver_number( HKEY class, const WCHAR *guid, BOOL *found )
{
    WCHAR sub[16], value[40];
    DWORD len, size;
    int i, number, free_number = -1, used[1000] = {0};
    HKEY key;

    *found = FALSE;
    for (i = 0; len = ARRAY_SIZE(sub), !RegEnumKeyExW( class, i, sub, &len, NULL, NULL, NULL, NULL ); i++)
    {
        number = wcstol( sub, NULL, 10 );
        if (number >= 0 && number < ARRAY_SIZE(used)) used[number] = 1;
        if (RegOpenKeyExW( class, sub, 0, KEY_QUERY_VALUE, &key )) continue;
        size = sizeof(value);
        if (!RegQueryValueExW( key, L"NetCfgInstanceId", NULL, NULL, (BYTE *)value, &size ) && !wcsicmp( value, guid ))
        {
            *found = TRUE;
            RegCloseKey( key );
            return number;
        }
        RegCloseKey( key );
    }
    for (i = 0; i < ARRAY_SIZE(used) && free_number < 0; i++) if (!used[i]) free_number = i;
    return free_number;
}

/* what XP's and Windows 7's netcfgx.dll read of an adapter's driver key */
static void write_driver( HKEY key, const struct adapter *adapter, const WCHAR *instance )
{
    /* XP and Windows 2000 have no TCP/IP version 6 to bind */
    static const WCHAR upper_bind[] = L"Tcpip\0Tcpip6\0", xp_upper_bind[] = L"Tcpip\0";
    BOOL xp = win4wine_shell() == WIN4WINE_SHELL_XP || win4wine_shell() == WIN4WINE_SHELL_WIN2K;
    WCHAR export[64];
    HKEY sub;

    set_string( key, L"ComponentId", L"root\\linuxnet" );
    set_string( key, L"MatchingDeviceId", L"root\\linuxnet" );
    set_string( key, L"DeviceInstanceID", instance );
    set_dword( key, L"*IfType", adapter->wireless ? 71 : 6 );  /* IF_TYPE_IEEE80211 or ETHERNET_CSMACD */
    set_dword( key, L"*MediaType", adapter->wireless ? 16 : 0 );  /* NdisMediumNative802_11 or 802_3 */
    set_dword( key, L"*PhysicalMediaType", adapter->wireless ? 9 : 14 );  /* Native802_11 or 802_3 */
    if (!RegCreateKeyExW( key, L"Ndi\\Interfaces", 0, NULL, 0, KEY_SET_VALUE, NULL, &sub, NULL ))
    {
        set_string( sub, L"UpperRange", L"ndis5" );
        set_string( sub, L"LowerRange", adapter->wireless ? L"wlan,ethernet" : L"ethernet" );
        RegCloseKey( sub );
    }
    if (!RegCreateKeyExW( key, L"Ndi", 0, NULL, 0, KEY_SET_VALUE, NULL, &sub, NULL ))
    {
        set_string( sub, L"Service", L"linuxnet" );
        RegCloseKey( sub );
    }
    if (!RegCreateKeyExW( key, L"Linkage", 0, NULL, 0, KEY_SET_VALUE, NULL, &sub, NULL ))
    {
        if (xp) RegSetValueExW( sub, L"UpperBind", 0, REG_MULTI_SZ, (const BYTE *)xp_upper_bind, sizeof(xp_upper_bind) );
        else RegSetValueExW( sub, L"UpperBind", 0, REG_MULTI_SZ, (const BYTE *)upper_bind, sizeof(upper_bind) );
        RegSetValueExW( sub, L"RootDevice", 0, REG_MULTI_SZ, (const BYTE *)adapter->guid,
                        (lstrlenW( adapter->guid ) + 2) * sizeof(WCHAR) );
        /* XP's netcfgx.dll reads it as Windows has it, a list */
        memset( export, 0, sizeof(export) );
        swprintf( export, ARRAY_SIZE(export) - 1, L"\\Device\\%s", adapter->guid );
        RegSetValueExW( sub, L"Export", 0, REG_MULTI_SZ, (const BYTE *)export,
                        (lstrlenW( export ) + 2) * sizeof(WCHAR) );
        RegCloseKey( sub );
    }
}

/* whether the adapter's device is new */
static BOOL write_device( HKEY enum_key, HKEY class, HKEY network, const struct adapter *adapter )
{
    WCHAR sub[16], driver[64], instance[32], path[64], name[96];
    BOOL found;
    int number = driver_number( class, adapter->guid, &found );
    HKEY key, linkage;
    DWORD flags, size = sizeof(flags);

    if (number < 0) return FALSE;
    swprintf( sub, ARRAY_SIZE(sub), L"%04d", number );
    swprintf( driver, ARRAY_SIZE(driver), NET_CLASS L"\\%s", sub );
    swprintf( instance, ARRAY_SIZE(instance), L"ROOT\\NET\\%s", sub );

    if (!RegCreateKeyExW( enum_key, sub, 0, NULL, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, NULL, &key, NULL ))
    {
        set_string( key, L"ClassGUID", NET_CLASS );
        set_string( key, L"Class", L"Net" );
        set_string( key, L"Driver", driver );
        set_string( key, L"DeviceDesc", adapter->model );
        /* A disabled connection's device (netman.dll's Disconnect) stays
         * disabled, until its profile is active again. */
        if (RegQueryValueExW( key, L"ConfigFlags", NULL, NULL, (BYTE *)&flags, &size )) flags = 0;
        if (adapter->active) flags &= ~CONFIGFLAG_DISABLED;
        set_dword( key, L"ConfigFlags", flags );
        RegCloseKey( key );
    }
    if (!RegCreateKeyExW( class, sub, 0, NULL, 0, KEY_SET_VALUE | KEY_CREATE_SUB_KEY, NULL, &key, NULL ))
    {
        set_string( key, L"NetCfgInstanceId", adapter->guid );
        set_string( key, L"DriverDesc", adapter->model );
        set_dword( key, L"Characteristics", NCF_PHYSICAL | NCF_HAS_UI );
        if (!RegCreateKeyExW( key, L"Linkage", 0, NULL, 0, KEY_SET_VALUE, NULL, &linkage, NULL ))
        {
            swprintf( path, ARRAY_SIZE(path), L"\\Device\\%s", adapter->guid );
            set_string( linkage, L"Export", path );
            set_string( linkage, L"RootDevice", adapter->guid );
            set_string( linkage, L"UpperBind", L"Tcpip" );
            RegCloseKey( linkage );
        }
        if (win4wine_shell() != WIN4WINE_SHELL_REACTOS) write_driver( key, adapter, instance );
        RegCloseKey( key );
    }
    swprintf( path, ARRAY_SIZE(path), L"%s\\Connection", adapter->guid );
    if (RegOpenKeyExW( network, path, 0, KEY_SET_VALUE, &key ))
    {
        connection_name( network, adapter, name, ARRAY_SIZE(name) );
        if (RegCreateKeyExW( network, path, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL )) return !found;
        set_string( key, L"Name", name );
    }
    set_string( key, L"PnpInstanceID", instance );
    RegCloseKey( key );
    return !found;
}

/* The devices of interfaces that are gone; whether there were any. */
static BOOL remove_devices( HKEY enum_key, HKEY class, const struct adapter *list, unsigned int count )
{
    BOOL removed = FALSE;
    WCHAR sub[16], value[40];
    DWORD len, size;
    unsigned int i, j;
    HKEY key;

    for (i = 0; len = ARRAY_SIZE(sub), !RegEnumKeyExW( enum_key, i, sub, &len, NULL, NULL, NULL, NULL ); )
    {
        BOOL present = FALSE;

        value[0] = 0;
        if (!RegOpenKeyExW( class, sub, 0, KEY_QUERY_VALUE, &key ))
        {
            size = sizeof(value);
            RegQueryValueExW( key, L"NetCfgInstanceId", NULL, NULL, (BYTE *)value, &size );
            RegCloseKey( key );
        }
        for (j = 0; j < count; j++) if (list[j].guid[0] && !wcsicmp( list[j].guid, value )) present = TRUE;
        if (present || RegDeleteTreeW( enum_key, sub )) i++;
        else
        {
            TRACE( "removed %s (%s)\n", debugstr_w(sub), debugstr_w(value) );
            removed = TRUE;
        }
    }
    return removed;
}

void win4wine_net_adapters( const GUID *class_guid )
{
    static const GUID net = {0x4d36e972, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
    struct adapter *list;
    unsigned int count, i, j;
    HKEY enum_key, class, network;
    char helper[4];
    int result;

    if (win4wine_shell() != WIN4WINE_SHELL_XP && win4wine_shell() != WIN4WINE_SHELL_REACTOS &&
        win4wine_shell() != WIN4WINE_SHELL_WIN7 && win4wine_shell() != WIN4WINE_SHELL_WIN2K) return;
    if (class_guid && !IsEqualGUID( class_guid, &net )) return;
    if (!GetEnvironmentVariableA( "WIN4WINE_SETTINGS", helper, sizeof(helper) )) return;
    if (!(list = calloc( MAX_ADAPTERS, sizeof(*list) ))) return;

    /* changes the watch has not sent yet, before the profiles' settings are
     * written again (Windows 7's Network Connections enumerates the adapters
     * again as soon as their TCP/IP properties are applied) */
    send_changes();
    if ((result = read_adapters( list )) < 0)
    {
        free( list );
        return;
    }
    count = result;
    match_guids( list, count );

    EnterCriticalSection( &section );
    if (!RegCreateKeyExW( HKEY_LOCAL_MACHINE, ENUM_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &enum_key, NULL ))
    {
        if (!RegCreateKeyExW( HKEY_LOCAL_MACHINE, CLASS_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &class, NULL ))
        {
            if (!RegCreateKeyExW( HKEY_LOCAL_MACHINE, NETWORK_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &network, NULL ))
            {
                BOOL changed = FALSE;

                for (i = 0; i < count; i++)
                    if (list[i].guid[0] && write_device( enum_key, class, network, &list[i] )) changed = TRUE;
                if (remove_devices( enum_key, class, list, count )) changed = TRUE;
                if (changed && win4wine_shell() != WIN4WINE_SHELL_REACTOS)
                    RegDeleteKeyValueW( HKEY_LOCAL_MACHINE, L"System\\CurrentControlSet\\Control\\Network", L"Config" );
                RegCloseKey( network );
            }
            RegCloseKey( class );
        }
        RegCloseKey( enum_key );
    }
    /* the settings of the adapters, and what the watch compares them with */
    for (i = j = 0; i < count; i++)
    {
        if (!list[i].guid[0]) continue;
        write_settings( &list[i] );
        read_settings( list[i].guid, list[i].written, ARRAY_SIZE(list[i].written) );
        adapters[j++] = list[i];
    }
    adapter_count = j;
    LeaveCriticalSection( &section );
    free( list );

    if (!InterlockedExchange( &watching, 1 ))
    {
        HMODULE module;
        HANDLE thread;

        /* the watch outlives a program's FreeLibrary */
        GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            (const WCHAR *)win4wine_net_adapters, &module );
        if ((thread = CreateThread( NULL, 0, watch_settings, NULL, 0, NULL ))) CloseHandle( thread );
    }
}
