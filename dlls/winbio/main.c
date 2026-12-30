/*
 * Windows Biometric Framework
 *
 * win4wine: a computer without biometric units, so that what asks about them
 * (Windows 7's User Accounts, before it deletes an account) is told so
 * instead of ending at a stub.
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

WINE_DEFAULT_DEBUG_CHANNEL(winbio);

/* WINBIO_E_INVALID_UNIT: winbio_err.h */
#define WINBIO_E_INVALID_UNIT ((HRESULT)0x8009800f)

HRESULT WINAPI WinBioEnumBiometricUnits( ULONG factor, void **units, SIZE_T *count )
{
    TRACE( "%#lx %p %p: none\n", factor, units, count );
    if (!units || !count) return E_POINTER;
    *units = NULL;
    *count = 0;
    return S_OK;
}

HRESULT WINAPI WinBioEnumServiceProviders( ULONG factor, void **providers, SIZE_T *count )
{
    TRACE( "%#lx %p %p: none\n", factor, providers, count );
    if (!providers || !count) return E_POINTER;
    *providers = NULL;
    *count = 0;
    return S_OK;
}

HRESULT WINAPI WinBioEnumEnrollments( ULONG session, ULONG unit, void *identity, void **subfactors, SIZE_T *count )
{
    TRACE( "%#lx %#lx %p %p %p\n", session, unit, identity, subfactors, count );
    if (subfactors) *subfactors = NULL;
    if (count) *count = 0;
    return WINBIO_E_INVALID_UNIT;
}

HRESULT WINAPI WinBioOpenSession( ULONG factor, ULONG pool, ULONG flags, ULONG *units, SIZE_T count,
                                  GUID *database, ULONG *session )
{
    TRACE( "%#lx %#lx %#lx %p %Iu %p %p\n", factor, pool, flags, units, count, database, session );
    if (session) *session = 0;
    return WINBIO_E_INVALID_UNIT;
}

HRESULT WINAPI WinBioCloseSession( ULONG session )
{
    TRACE( "%#lx\n", session );
    return S_OK;
}

HRESULT WINAPI WinBioDeleteTemplate( ULONG session, ULONG unit, void *identity, UCHAR subfactor )
{
    TRACE( "%#lx %#lx %p %u\n", session, unit, identity, subfactor );
    return WINBIO_E_INVALID_UNIT;
}

HRESULT WINAPI WinBioFree( void *address )
{
    TRACE( "%p\n", address );
    HeapFree( GetProcessHeap(), 0, address );
    return S_OK;
}

/* Of credentials (a password kept for a fingerprint) there are none. The
 * WINBIO_IDENTITY goes by value: on x86-64, which these are for, by pointer. */
#ifdef _WIN64
HRESULT WINAPI WinBioRemoveCredential( const void *identity, ULONG type )
{
    TRACE( "%p %lu: none\n", identity, type );
    return S_OK;
}

HRESULT WINAPI WinBioGetCredentialState( const void *identity, ULONG type, ULONG *state )
{
    TRACE( "%p %lu %p: none\n", identity, type, state );
    if (!state) return E_POINTER;
    *state = 1;  /* WINBIO_CREDENTIAL_NOT_SET */
    return S_OK;
}
#endif

HRESULT WINAPI WinBioRemoveAllCredentials( void )
{
    TRACE( "none\n" );
    return S_OK;
}

HRESULT WINAPI WinBioRemoveAllDomainCredentials( void )
{
    TRACE( "none\n" );
    return S_OK;
}
