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

/* whether the session's shell shows the wireless interfaces: Windows 7's */
BOOL wireless_enabled(void);

DWORD wireless_enum( WLAN_INTERFACE_INFO_LIST **list );
DWORD wireless_networks( const GUID *guid, WLAN_AVAILABLE_NETWORK_LIST **list );
DWORD wireless_query( const GUID *guid, WLAN_INTF_OPCODE opcode, DWORD *size, void **data );
DWORD wireless_register( HANDLE handle, DWORD source, WLAN_NOTIFICATION_CALLBACK callback,
                         void *context, DWORD *previous );
