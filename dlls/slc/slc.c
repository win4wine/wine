/*
 *
 * Copyright 2008 Alistair Leslie-Hughes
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

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/debug.h"

#include "slpublic.h"
#include "slerror.h"

WINE_DEFAULT_DEBUG_CHANNEL(slc);

HRESULT WINAPI SLGetWindowsInformation(LPCWSTR name, SLDATATYPE *type, UINT *val, LPBYTE *size)
{
    FIXME("(%s %p %p %p) stub\n", debugstr_w(name), type, val, size );

    return SL_E_RIGHT_NOT_GRANTED;
}

HRESULT WINAPI SLGetWindowsInformationDWORD(LPCWSTR lpszValueName, LPDWORD pdwValue)
{
    UNICODE_STRING nameW;
    NTSTATUS status;
    ULONG type, len;

    TRACE("(%s)\n", debugstr_w(lpszValueName) );

    if (!lpszValueName || !pdwValue)
        return E_INVALIDARG;
    if (!lpszValueName[0])
        return SL_E_RIGHT_NOT_GRANTED;

    RtlInitUnicodeString( &nameW, lpszValueName );
    status = NtQueryLicenseValue( &nameW, &type, pdwValue, sizeof(DWORD), &len );

    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
        return SL_E_VALUE_NOT_FOUND;
    if ((!status || status == STATUS_BUFFER_TOO_SMALL) && (type != REG_DWORD))
        return SL_E_DATATYPE_MISMATCHED;

    return status ? E_FAIL : S_OK;
}

HRESULT WINAPI SLGetSLIDList(HSLC handle, SLIDTYPE query_type, const SLID *query, SLIDTYPE return_type,
                             UINT *count, SLID **ids)
{
    FIXME("(%p %u %s %u %p %p) stub\n", handle, query_type, debugstr_guid(query), return_type, count, ids );

    if (!count || !ids)
        return E_INVALIDARG;
    *count = 0;
    *ids = NULL;
    return SL_E_RIGHT_NOT_GRANTED;
}

HRESULT WINAPI SLGetPKeyInformation(HSLC handle, const SLID *pkey, LPCWSTR name, SLDATATYPE *type,
                                    UINT *size, PBYTE *value)
{
    FIXME("(%p %s %s %p %p %p) stub\n", handle, debugstr_guid(pkey), debugstr_w(name), type, size, value );

    return SL_E_RIGHT_NOT_GRANTED;
}

HRESULT WINAPI SLGetProductSkuInformation(HSLC handle, const SLID *sku, LPCWSTR name, SLDATATYPE *type,
                                          UINT *size, PBYTE *value)
{
    FIXME("(%p %s %s %p %p %p) stub\n", handle, debugstr_guid(sku), debugstr_w(name), type, size, value );

    return SL_E_RIGHT_NOT_GRANTED;
}

HRESULT WINAPI SLIsWindowsGenuineLocal(const SLID *app, SL_GENUINE_STATE *state, SL_NONGENUINE_UI_OPTIONS *options)
{
    FIXME("(%s %p %p) stub\n", debugstr_guid(app), state, options );

    if (!app || !state)
        return E_INVALIDARG;
    return SL_E_RIGHT_NOT_GRANTED;
}

HRESULT WINAPI SLRegisterEvent(HSLC handle, LPCWSTR name, const SLID *app, HANDLE event)
{
    FIXME("(%p %s %s %p) stub\n", handle, debugstr_w(name), debugstr_guid(app), event );

    return S_OK;
}

HRESULT WINAPI SLUnregisterEvent(HSLC handle, LPCWSTR name, const SLID *app, HANDLE event)
{
    FIXME("(%p %s %s %p) stub\n", handle, debugstr_w(name), debugstr_guid(app), event );

    return S_OK;
}
