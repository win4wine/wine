/*
 * Network Location Awareness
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
#include <stdlib.h>
#include <string.h>

#include "winsock2.h"
#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "ws2tcpip.h"
#include "iphlpapi.h"
#include "objbase.h"
#include "wlanapi.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(nlaapi);

/* Windows 7's network windows (WlanMM.dll, WLanConn.dll, netshell.dll) ask
 * the Network Location Awareness service about an adapter through this
 * library, whose functions Microsoft does not document: here is what those
 * windows use. The arguments are as these files pass them, and the answers
 * as Windows 7's own library gives them to a program that asks the same.
 *
 * A query is opened for a set of item types and asked for the items of an
 * adapter, which it has while the adapter is connected to a network. The
 * windows look at one, the connectivity: a wireless network without it is
 * still connecting, or has limited access. */

#define NLA_TYPE_CONNECTIVITY 2
#define NLA_TYPE_ADAPTER      5  /* as a key: the adapter's GUID, a string */

struct nla_key
{
    DWORD type;
    SIZE_T size;     /* of data, in bytes */
    WCHAR data[1];
};

struct nla_item
{
    DWORD type;
    DWORD count;
    SIZE_T size;     /* of data, in bytes */
    DWORD data[6];
};

struct nla_data_set
{
    DWORD count;
    struct nla_item **items;
    void *reserved;
};

struct type_set
{
    DWORD count;
};

/* A wireless adapter that is between two networks, or whose key is being
 * checked: Linux has an address before wlanapi.dll tells of the network. */
static BOOL is_connecting( const char *name )
{
    WLAN_INTERFACE_STATE *state;
    WCHAR str[64];
    BOOL ret = FALSE;
    HANDLE handle;
    DWORD size;
    GUID guid;

    if (!MultiByteToWideChar( CP_ACP, 0, name, -1, str, ARRAY_SIZE(str) ) || CLSIDFromString( str, &guid )) return FALSE;
    if (WlanOpenHandle( 2, NULL, &size, &handle )) return FALSE;
    if (!WlanQueryInterface( handle, &guid, wlan_intf_opcode_interface_state, NULL, &size, (void **)&state, NULL ))
    {
        ret = *state != wlan_interface_state_connected;
        WlanFreeMemory( state );
    }
    WlanCloseHandle( handle, NULL );
    return ret;
}

/* has the adapter an address that others can reach? */
static BOOL is_connected( const char *guid, DWORD *speed )
{
    ULONG size = 16384, ret, flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    IP_ADAPTER_ADDRESSES *adapters = NULL, *adapter;
    IP_ADAPTER_UNICAST_ADDRESS *addr;
    BOOL connected = FALSE;

    do
    {
        free( adapters );
        if (!(adapters = malloc( size ))) return FALSE;
        ret = GetAdaptersAddresses( AF_UNSPEC, flags, NULL, adapters, &size );
    } while (ret == ERROR_BUFFER_OVERFLOW);

    for (adapter = ret ? NULL : adapters; adapter; adapter = adapter->Next)
    {
        if (stricmp( adapter->AdapterName, guid )) continue;
        if (adapter->OperStatus != IfOperStatusUp || is_connecting( guid )) break;
        for (addr = adapter->FirstUnicastAddress; addr && !connected; addr = addr->Next)
        {
            const SOCKADDR_IN *in = (const SOCKADDR_IN *)addr->Address.lpSockaddr;
            const SOCKADDR_IN6 *in6 = (const SOCKADDR_IN6 *)addr->Address.lpSockaddr;

            if (in->sin_family == AF_INET)
                connected = in->sin_addr.S_un.S_un_b.s_b1 != 169 || in->sin_addr.S_un.S_un_b.s_b2 != 254;
            else if (in->sin_family == AF_INET6)
                connected = !IN6_IS_ADDR_LINKLOCAL( &in6->sin6_addr );
        }
        *speed = min( adapter->TransmitLinkSpeed / 1000000, MAXDWORD );
        break;
    }
    free( adapters );
    return connected;
}

/***********************************************************************
 *		NlaCreateTypeSet (nlaapi.@)
 */
DWORD WINAPI NlaCreateTypeSet( struct type_set **set )
{
    TRACE( "%p\n", set );

    return (*set = calloc( 1, sizeof(**set) )) ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}

/***********************************************************************
 *		NlaAddToTypeSet (nlaapi.@)
 */
DWORD WINAPI NlaAddToTypeSet( struct type_set *set, DWORD count, DWORD type )
{
    TRACE( "%p %lu %lu\n", set, count, type );

    set->count++;
    return ERROR_SUCCESS;
}

/***********************************************************************
 *		NlaDeleteTypeSet (nlaapi.@)
 */
DWORD WINAPI NlaDeleteTypeSet( struct type_set *set )
{
    TRACE( "%p\n", set );

    free( set );
    return ERROR_SUCCESS;
}

/***********************************************************************
 *		NlaOpenQuery (nlaapi.@)
 */
DWORD WINAPI NlaOpenQuery( const WCHAR *machine, DWORD unknown1, struct type_set *set, DWORD unknown2, HANDLE *query )
{
    TRACE( "%s %#lx %p %#lx %p\n", debugstr_w(machine), unknown1, set, unknown2, query );

    return (*query = malloc( 1 )) ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}

/***********************************************************************
 *		NlaCloseQuery (nlaapi.@)
 */
DWORD WINAPI NlaCloseQuery( HANDLE query )
{
    TRACE( "%p\n", query );

    free( query );
    return ERROR_SUCCESS;
}

/***********************************************************************
 *		NlaQueryNetDataEx (nlaapi.@)
 *
 * The items of type TYPE of the network that has KEY.
 */
DWORD WINAPI NlaQueryNetDataEx( HANDLE query, DWORD unknown, const struct nla_key *key, DWORD type,
                                struct nla_data_set *set )
{
    struct nla_item *item;
    DWORD speed = 0;
    char guid[64];

    TRACE( "%p %#lx %p %lu %p\n", query, unknown, key, type, set );

    memset( set, 0, sizeof(*set) );
    if (!key || key->type != NLA_TYPE_ADAPTER || type != NLA_TYPE_CONNECTIVITY)
    {
        FIXME( "key %lu, type %lu\n", key ? key->type : 0, type );
        return ERROR_SUCCESS;
    }
    if (!WideCharToMultiByte( CP_ACP, 0, key->data, -1, guid, sizeof(guid), NULL, NULL )) return ERROR_INVALID_DATA;
    if (!is_connected( guid, &speed )) return ERROR_SUCCESS;

    if (!(set->items = malloc( sizeof(*set->items) + sizeof(*item) ))) return ERROR_NOT_ENOUGH_MEMORY;
    item = (struct nla_item *)(set->items + 1);
    memset( item, 0, sizeof(*item) );
    item->type = NLA_TYPE_CONNECTIVITY;
    item->count = 1;
    item->size = sizeof(item->data);
    item->data[0] = 1;
    item->data[1] = speed;
    item->data[3] = 1;
    set->items[0] = item;
    set->count = 1;
    return ERROR_SUCCESS;
}

/***********************************************************************
 *		NlaDeleteDataSet (nlaapi.@)
 */
DWORD WINAPI NlaDeleteDataSet( struct nla_data_set *set )
{
    TRACE( "%p\n", set );

    free( set->items );
    memset( set, 0, sizeof(*set) );
    return ERROR_SUCCESS;
}
