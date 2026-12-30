/*
 * Credential Vault client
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
#include "winerror.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(vaultcli);

/* Windows' vaultcli asks the Credential Vault service (vaultsvc) for
 * everything. Wine has no such service, so there are no vaults: Windows 7's
 * Credential Manager then shows its "not found" message and an empty page,
 * as it does when it cannot reach the service, instead of crashing in the
 * native client. */
#define NO_VAULT HRESULT_FROM_WIN32(ERROR_NOT_FOUND)

HRESULT WINAPI VaultEnumerateVaults( DWORD flags, DWORD *count, GUID **vaults )
{
    FIXME( "%#lx %p %p: no vault service\n", flags, count, vaults );
    if (count) *count = 0;
    if (vaults) *vaults = NULL;
    return NO_VAULT;
}

HRESULT WINAPI VaultOpenVault( GUID *vault, DWORD flags, HANDLE *handle )
{
    FIXME( "%s %#lx %p: no vault service\n", debugstr_guid(vault), flags, handle );
    if (handle) *handle = NULL;
    return NO_VAULT;
}

HRESULT WINAPI VaultCloseVault( HANDLE *handle )
{
    TRACE( "%p\n", handle );
    return S_OK;
}

HRESULT WINAPI VaultFree( void *memory )
{
    TRACE( "%p\n", memory );
    HeapFree( GetProcessHeap(), 0, memory );
    return S_OK;
}

HRESULT WINAPI VaultGetInformation( HANDLE vault, DWORD flags, void *info )
{
    FIXME( "%p %#lx %p: no vault service\n", vault, flags, info );
    return NO_VAULT;
}

HRESULT WINAPI VaultEnumerateItems( HANDLE vault, DWORD flags, DWORD *count, void **items )
{
    FIXME( "%p %#lx %p %p: no vault service\n", vault, flags, count, items );
    if (count) *count = 0;
    if (items) *items = NULL;
    return NO_VAULT;
}

HRESULT WINAPI VaultEnumerateItemTypes( HANDLE vault, DWORD flags, DWORD *count, void **types )
{
    FIXME( "%p %#lx %p %p: no vault service\n", vault, flags, count, types );
    if (count) *count = 0;
    if (types) *types = NULL;
    return NO_VAULT;
}
