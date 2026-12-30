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

/* wlanapi.rc */
#define IDS_OK     1
#define IDS_CANCEL 2

#ifndef RC_INVOKED

/* whether the session's shell shows the wireless interfaces: Windows 7's */
BOOL wireless_enabled(void);

DWORD wireless_enum( WLAN_INTERFACE_INFO_LIST **list );
DWORD wireless_networks( const GUID *guid, WLAN_AVAILABLE_NETWORK_LIST **list );
DWORD wireless_bss( const GUID *guid, const DOT11_SSID *ssid, BOOL secured, WLAN_BSS_LIST **list );
DWORD wireless_profiles( const GUID *guid, WLAN_PROFILE_INFO_LIST **list );
DWORD wireless_capability( const GUID *guid, WLAN_INTERFACE_CAPABILITY **capability );
DWORD wireless_scan( const GUID *guid );
DWORD wireless_connect( const GUID *guid, WLAN_CONNECTION_MODE mode, const WCHAR *profile, const DOT11_SSID *ssid );
DWORD wireless_disconnect( const GUID *guid );
DWORD wireless_keep( const GUID *guid, const WCHAR *profile );
DWORD wireless_query( const GUID *guid, WLAN_INTF_OPCODE opcode, DWORD *size, void **data );
DWORD wireless_register( HANDLE handle, DWORD source, WLAN_NOTIFICATION_CALLBACK callback,
                         void *context, DWORD *previous );

#define KEY_SIZE 65  /* the longest is 64 characters */

#define KEY_REFUSED   5   /* the helper's exit status */
#define KEY_CANCELLED -2

int ask_key( const WCHAR *network, BOOL wep, int (*connect)( const WCHAR *key, void *arg ), void *arg,
             BOOL *cancelled );
BOOL close_wizard(void);
BOOL cancel_key(void);

#endif
