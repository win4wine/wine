/*
 * Terminal Services helpers (win4wine)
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

WINE_DEFAULT_DEBUG_CHANNEL(utildll);

/***********************************************************************
 *           GetUserFromSid   (UTILDLL.@)
 *
 * The name of a user, without the domain; COUNT is in characters. An unknown
 * one gets an empty name.
 */
void WINAPI GetUserFromSid( PSID sid, WCHAR *name, ULONG count )
{
    WCHAR user[256], domain[256];
    DWORD user_len = ARRAY_SIZE(user), domain_len = ARRAY_SIZE(domain);
    SID_NAME_USE use;

    TRACE( "%p %p %lu\n", sid, name, count );

    if (!name || !count) return;
    if (!sid || !LookupAccountSidW( NULL, sid, user, &user_len, domain, &domain_len, &use )) user[0] = 0;
    lstrcpynW( name, user, count );
}

/***********************************************************************
 *           CachedGetUserFromSid   (UTILDLL.@)
 *
 * Task Manager's: the same, and the last names are remembered. COUNT returns
 * the length.
 */
void WINAPI CachedGetUserFromSid( PSID sid, WCHAR *name, ULONG *count )
{
    static CRITICAL_SECTION section = { NULL, -1, 0, 0, 0, 0 };
    static struct { BYTE sid[SECURITY_MAX_SID_SIZE]; WCHAR name[64]; } cache[16];
    static unsigned int used, next;
    unsigned int i;

    TRACE( "%p %p %p\n", sid, name, count );

    if (!name || !count || !*count) return;
    name[0] = 0;
    if (sid && IsValidSid( sid ) && GetLengthSid( sid ) <= SECURITY_MAX_SID_SIZE)
    {
        EnterCriticalSection( &section );
        for (i = 0; i < used; i++) if (EqualSid( sid, cache[i].sid )) break;
        if (i == used)
        {
            if (used < ARRAY_SIZE(cache)) used++;
            else i = next++ % ARRAY_SIZE(cache);
            CopySid( sizeof(cache[i].sid), cache[i].sid, sid );
            GetUserFromSid( sid, cache[i].name, ARRAY_SIZE(cache[i].name) );
        }
        lstrcpynW( name, cache[i].name, *count );
        LeaveCriticalSection( &section );
    }
    *count = lstrlenW( name );
}
