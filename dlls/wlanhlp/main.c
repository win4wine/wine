/*
 * What Windows 7's wireless windows need beside wlanapi.dll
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

#include "windef.h"
#include "winbase.h"

#include "wine/debug.h"

#include "wlanapi.h"

WINE_DEFAULT_DEBUG_CHANNEL(wlanapi);

/* Windows 7's list of the wireless networks (WlanMM.dll) and the window that
 * connects (WLanConn.dll) call this library, which Microsoft does not
 * document: here is what they were seen to call. Two of the functions are
 * wlanapi.dll's without a handle; the arguments of the others are partly
 * unknown, and Windows' questions to the user (the "UI requests") do not
 * exist here, as wlanapi.dll asks for a network's key by itself. */

DWORD WINAPI wlanhlp_success(void)
{
    TRACE( "\n" );
    return ERROR_SUCCESS;
}

DWORD WINAPI wlanhlp_not_supported(void)
{
    FIXME( "not supported\n" );
    return ERROR_NOT_SUPPORTED;
}

/***********************************************************************
 *		WlanPrivateGetAvailableNetworkList (wlanhlp.@)
 */
DWORD WINAPI WlanPrivateGetAvailableNetworkList( const GUID *guid, DWORD flags, void *reserved,
                                                 WLAN_AVAILABLE_NETWORK_LIST **list )
{
    DWORD version, ret;
    HANDLE handle;

    TRACE( "%s %#lx %p %p\n", debugstr_guid(guid), flags, reserved, list );

    if ((ret = WlanOpenHandle( 2, NULL, &version, &handle ))) return ret;
    ret = WlanGetAvailableNetworkList( handle, guid, flags, reserved, list );
    WlanCloseHandle( handle, NULL );
    return ret;
}

/***********************************************************************
 *		WlanInternalScan (wlanhlp.@)
 */
DWORD WINAPI WlanInternalScan( const GUID *guid, const DOT11_SSID *ssid, void *data, void *reserved )
{
    DWORD version, ret;
    HANDLE handle;

    TRACE( "%s %p %p %p\n", debugstr_guid(guid), ssid, data, reserved );

    if ((ret = WlanOpenHandle( 2, NULL, &version, &handle ))) return ret;
    ret = WlanScan( handle, guid, ssid, NULL, NULL );
    WlanCloseHandle( handle, NULL );
    return ret;
}

/***********************************************************************
 *		WlanQueryCreateAllUserProfileRestricted (wlanhlp.@)
 *
 * May only an administrator make profiles for everybody? The second value
 * is probably where the answer comes from.
 */
DWORD WINAPI WlanQueryCreateAllUserProfileRestricted( BOOL *restricted, DWORD *source )
{
    TRACE( "%p %p\n", restricted, source );

    if (restricted) *restricted = FALSE;
    if (source) *source = 0;
    return ERROR_SUCCESS;
}
