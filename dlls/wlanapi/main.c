/*
 * Copyright 2010 Ričardas Barkauskas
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

/* How does this DLL work?
 * This DLL is used to probe and configure wireless access points using the
 * available wireless interfaces. Most functions are tied to a handle that is
 * first obtained by calling WlanOpenHandle. Usually it is followed by a call
 * to WlanEnumInterfaces and then for each interface a WlanScan call is made.
 * WlanScan starts a parallel access point discovery that delivers the ready
 * response through the callback registered by WlanRegisterNotification. After
 * that the program calls WlanGetAvailableNetworkList or WlanGetNetworkBssList.
 */

#include <stdarg.h>

#include "windef.h"
#include "winbase.h"
#include "wine/debug.h"

#include "wlanapi.h"
#include "wireless.h"

WINE_DEFAULT_DEBUG_CHANNEL(wlanapi);

#define WLAN_MAGIC 0x574c414e /* WLAN */

static struct wine_wlan
{
    DWORD magic, cli_version;
} handle_table[16];

static struct wine_wlan* handle_index(HANDLE handle)
{
    ULONG_PTR i = (ULONG_PTR)handle - 1;

    if (i < ARRAY_SIZE(handle_table) && handle_table[i].magic == WLAN_MAGIC)
        return &handle_table[i];

    return NULL;
}

static HANDLE handle_new(struct wine_wlan **entry)
{
    ULONG_PTR i;

    for (i = 0; i < ARRAY_SIZE(handle_table); i++)
    {
        if (handle_table[i].magic == 0)
        {
            *entry = &handle_table[i];
            return (HANDLE)(i + 1);
        }
    }

    return NULL;
}

DWORD WINAPI WlanEnumInterfaces(HANDLE handle, void *reserved, WLAN_INTERFACE_INFO_LIST **interface_list)
{
    struct wine_wlan *wlan;
    WLAN_INTERFACE_INFO_LIST *ret_list;

    FIXME("(%p, %p, %p) semi-stub\n", handle, reserved, interface_list);

    if (!handle || reserved || !interface_list)
        return ERROR_INVALID_PARAMETER;

    wlan = handle_index(handle);
    if (!wlan)
        return ERROR_INVALID_HANDLE;

    if (wireless_enabled()) return wireless_enum(interface_list);

    ret_list = WlanAllocateMemory(sizeof(WLAN_INTERFACE_INFO_LIST));
    if (!ret_list)
        return ERROR_NOT_ENOUGH_MEMORY;

    memset(&ret_list->InterfaceInfo[0], 0, sizeof(WLAN_INTERFACE_INFO));
    ret_list->dwNumberOfItems = 0;
    ret_list->dwIndex = 0; /* unused in this function */
    *interface_list = ret_list;

    return ERROR_SUCCESS;
}

DWORD WINAPI WlanCloseHandle(HANDLE handle, void *reserved)
{
    struct wine_wlan *wlan;

    TRACE("(%p, %p)\n", handle, reserved);

    if (!handle || reserved)
        return ERROR_INVALID_PARAMETER;

    wlan = handle_index(handle);
    if (!wlan)
        return ERROR_INVALID_HANDLE;

    if (wireless_enabled()) wireless_register(handle, 0, NULL, NULL, NULL);
    wlan->magic = 0;
    return ERROR_SUCCESS;
}

DWORD WINAPI WlanOpenHandle(DWORD client_version, void *reserved, DWORD *negotiated_version, HANDLE *handle)
{
    struct wine_wlan *wlan;
    HANDLE ret_handle;

    TRACE("(%lu, %p, %p, %p)\n", client_version, reserved, negotiated_version, handle);

    if (reserved || !negotiated_version || !handle)
        return ERROR_INVALID_PARAMETER;

    if (client_version != 1 && client_version != 2)
        return ERROR_NOT_SUPPORTED;

    ret_handle = handle_new(&wlan);
    if (!ret_handle)
        return ERROR_REMOTE_SESSION_LIMIT_EXCEEDED;

    wlan->magic = WLAN_MAGIC;
    wlan->cli_version = *negotiated_version = client_version;
    *handle = ret_handle;

    return ERROR_SUCCESS;
}

DWORD WINAPI WlanScan(HANDLE handle, const GUID *guid, const DOT11_SSID *ssid,
                      const WLAN_RAW_DATA *raw, void *reserved)
{
    FIXME("(%p, %s, %p, %p, %p) stub\n",
          handle, wine_dbgstr_guid(guid), ssid, raw, reserved);

    if (wireless_enabled())
    {
        if (!handle || !guid || reserved) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_scan(guid);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanRegisterNotification(HANDLE handle, DWORD notify_source, BOOL ignore_dup,
                                      WLAN_NOTIFICATION_CALLBACK callback, void *context,
                                      void *reserved, DWORD *notify_prev)
{
    FIXME("(%p, %ld, %d, %p, %p, %p, %p) stub\n",
          handle, notify_source, ignore_dup, callback, context, reserved, notify_prev);

    if (wireless_enabled())
    {
        if (!handle || reserved) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_register(handle, notify_source, callback, context, notify_prev);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanGetAvailableNetworkList(HANDLE handle, const GUID *guid, DWORD flags,
                                         void *reserved, WLAN_AVAILABLE_NETWORK_LIST **network_list)
{
    FIXME("(%p, %s, 0x%lx, %p, %p) stub\n",
          handle, wine_dbgstr_guid(guid), flags, reserved, network_list);

    if (wireless_enabled())
    {
        if (!handle || !guid || reserved || !network_list) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_networks(guid, network_list);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanGetNetworkBssList(HANDLE handle, const GUID *guid, const DOT11_SSID *ssid, DOT11_BSS_TYPE type,
                                   BOOL secured, void *reserved, WLAN_BSS_LIST **list)
{
    FIXME("(%p, %s, %p, %d, %d, %p, %p) semi-stub\n",
          handle, wine_dbgstr_guid(guid), ssid, type, secured, reserved, list);

    if (wireless_enabled())
    {
        if (!handle || !guid || reserved || !list) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_bss(guid, ssid, secured, list);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanConnect(HANDLE handle, const GUID *guid, const WLAN_CONNECTION_PARAMETERS *params, void *reserved)
{
    FIXME("(%p, %s, %p, %p) semi-stub\n", handle, wine_dbgstr_guid(guid), params, reserved);

    if (wireless_enabled())
    {
        if (!handle || !guid || !params || reserved) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        TRACE("mode %d profile %s ssid %s flags %#lx\n", params->wlanConnectionMode,
              wine_dbgstr_w(params->strProfile), params->pDot11Ssid ?
              wine_dbgstr_an((const char *)params->pDot11Ssid->ucSSID, params->pDot11Ssid->uSSIDLength) : "(null)",
              params->dwFlags);
        switch (params->wlanConnectionMode)
        {
        case wlan_connection_mode_profile:
            if (!params->strProfile) return ERROR_INVALID_PARAMETER;
            return wireless_connect(guid, params->wlanConnectionMode, params->strProfile, NULL);
        case wlan_connection_mode_discovery_secure:
        case wlan_connection_mode_discovery_unsecure:
            if (!params->pDot11Ssid) return ERROR_INVALID_PARAMETER;
            return wireless_connect(guid, params->wlanConnectionMode, NULL, params->pDot11Ssid);
        default:
            return ERROR_NOT_SUPPORTED;
        }
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanReasonCodeToString(DWORD reason, DWORD size, WCHAR *buffer, void *reserved)
{
    FIXME("(%#lx, %lu, %p, %p) semi-stub\n", reason, size, buffer, reserved);

    if (!size || !buffer || reserved) return ERROR_INVALID_PARAMETER;
    buffer[0] = 0;
    return ERROR_SUCCESS;
}

DWORD WINAPI WlanSaveTemporaryProfile(HANDLE handle, const GUID *guid, const WCHAR *name, const WCHAR *security,
                                      DWORD flags, BOOL overwrite, void *reserved)
{
    FIXME("(%p, %s, %s, %s, %#lx, %d, %p) semi-stub\n", handle, wine_dbgstr_guid(guid), wine_dbgstr_w(name),
          wine_dbgstr_w(security), flags, overwrite, reserved);

    if (wireless_enabled())
    {
        if (!handle || !guid || !name || reserved) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_keep(guid, name);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanGetProfileList(HANDLE handle, const GUID *guid, void *reserved, WLAN_PROFILE_INFO_LIST **list)
{
    TRACE("(%p, %s, %p, %p)\n", handle, wine_dbgstr_guid(guid), reserved, list);

    if (wireless_enabled())
    {
        if (!handle || !guid || reserved || !list) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_profiles(guid, list);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanGetInterfaceCapability(HANDLE handle, const GUID *guid, void *reserved,
                                        WLAN_INTERFACE_CAPABILITY **capability)
{
    TRACE("(%p, %s, %p, %p)\n", handle, wine_dbgstr_guid(guid), reserved, capability);

    if (wireless_enabled())
    {
        if (!handle || !guid || reserved || !capability) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_capability(guid, capability);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

/* no network is allowed or denied by a filter */
DWORD WINAPI WlanGetFilterList(HANDLE handle, DWORD type, void *reserved, DOT11_NETWORK_LIST **list)
{
    TRACE("(%p, %#lx, %p, %p)\n", handle, type, reserved, list);

    if (wireless_enabled())
    {
        if (!handle || reserved || !list) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        if (!(*list = WlanAllocateMemory(sizeof(**list)))) return ERROR_NOT_ENOUGH_MEMORY;
        memset(*list, 0, sizeof(**list));
        return ERROR_SUCCESS;
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

/* The profiles are the host's. */
DWORD WINAPI WlanGetProfile(HANDLE handle, const GUID *guid, const WCHAR *name, void *reserved, WCHAR **xml,
                            DWORD *flags, DWORD *access)
{
    FIXME("(%p, %s, %s, %p, %p, %p, %p) stub\n", handle, wine_dbgstr_guid(guid), wine_dbgstr_w(name), reserved,
          xml, flags, access);
    return wireless_enabled() ? ERROR_NOT_FOUND : ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanDeleteProfile(HANDLE handle, const GUID *guid, const WCHAR *name, void *reserved)
{
    FIXME("(%p, %s, %s, %p) stub\n", handle, wine_dbgstr_guid(guid), wine_dbgstr_w(name), reserved);
    return wireless_enabled() ? ERROR_ACCESS_DENIED : ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanGetSecuritySettings(HANDLE handle, DWORD object, WLAN_OPCODE_VALUE_TYPE *type, WCHAR **sddl,
                                     DWORD *access)
{
    FIXME("(%p, %lu, %p, %p, %p) stub\n", handle, object, type, sddl, access);
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanExtractPsdIEDataList(HANDLE handle, DWORD size, const BYTE *data, const WCHAR *format,
                                      void *reserved, void **list)
{
    FIXME("(%p, %lu, %p, %s, %p, %p) stub\n", handle, size, data, wine_dbgstr_w(format), reserved, list);
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanSetPsdIEDataList(HANDLE handle, const WCHAR *format, const void *list, void *reserved)
{
    FIXME("(%p, %s, %p, %p) stub\n", handle, wine_dbgstr_w(format), list, reserved);
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanDisconnect(HANDLE handle, const GUID *guid, void *reserved)
{
    FIXME("(%p, %s, %p) semi-stub\n", handle, wine_dbgstr_guid(guid), reserved);

    if (wireless_enabled())
    {
        if (!handle || !guid || reserved) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        return wireless_disconnect(guid);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanQueryInterface(HANDLE handle, const GUID *guid, WLAN_INTF_OPCODE opcode,
                    void *reserved, DWORD *data_size, void **data, WLAN_OPCODE_VALUE_TYPE *opcode_type)
{
    FIXME("(%p, %s, 0x%x, %p, %p, %p, %p) stub\n",
          handle, wine_dbgstr_guid(guid), opcode, reserved, data_size, data, opcode_type);

    if (wireless_enabled())
    {
        if (!handle || !guid || reserved || !data_size || !data) return ERROR_INVALID_PARAMETER;
        if (!handle_index(handle)) return ERROR_INVALID_HANDLE;
        if (opcode_type) *opcode_type = wlan_opcode_value_type_query_only;
        return wireless_query(guid, opcode, data_size, data);
    }
    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanHostedNetworkQueryProperty(HANDLE handle, WLAN_HOSTED_NETWORK_OPCODE opcode,
                                            DWORD *data_size, void **data,
                                            WLAN_OPCODE_VALUE_TYPE *opcode_type, void *reserved)
{
    FIXME("(%p, 0x%x, %p, %p, %p, %p) stub\n",
          handle, opcode, data_size, data, opcode_type, reserved);

    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanHostedNetworkQuerySecondaryKey(HANDLE handle, DWORD *key_size, unsigned char *key,
                                                BOOL *passphrase, BOOL *persistent,
                                                WLAN_HOSTED_NETWORK_REASON *error, void *reserved)
{
    FIXME("(%p, %p, %p, %p, %p, %p, %p) stub\n",
          handle, key_size, key, passphrase, persistent, error, reserved);

    return ERROR_CALL_NOT_IMPLEMENTED;
}

DWORD WINAPI WlanHostedNetworkQueryStatus(HANDLE handle, WLAN_HOSTED_NETWORK_STATUS *status, void *reserved)
{
    FIXME("(%p, %p, %p) stub\n", handle, status, reserved);

    return ERROR_CALL_NOT_IMPLEMENTED;
}

void WINAPI WlanFreeMemory(void *ptr)
{
    TRACE("(%p)\n", ptr);

    HeapFree(GetProcessHeap(), 0, ptr);
}

void *WINAPI WlanAllocateMemory(DWORD size)
{
    void *ret;

    TRACE("(%ld)\n", size);

    if (!size)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return NULL;
    }

    ret = HeapAlloc(GetProcessHeap(), 0, size);
    if (!ret)
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);

    return ret;
}
