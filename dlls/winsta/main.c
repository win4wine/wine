/*
 * Winstation library implementation
 *
 * Copyright 2011 Austin English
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
#include "winternl.h"
#include "wine/debug.h"
#include "winsta.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(winsta);

BOOLEAN WINAPI WinStationQueryInformationA( HANDLE server, ULONG logon_id, WINSTATIONINFOCLASS class,
                                            void *info, ULONG len, ULONG *ret_len )
{
    FIXME( "%p %lu %u %p %lu %p\n", server, logon_id, class, info, len, ret_len );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/* WINSTATIONINFORMATIONW, as System Informer's phnt (winsta.h) has it: Microsoft
 * documents its size and where LogonId is (winternl.h). */
typedef struct
{
    WINSTATIONSTATECLASS ConnectState;
    WINSTATIONNAME WinStationName;
    ULONG LogonId;
    LARGE_INTEGER ConnectTime, DisconnectTime, LastInputTime, LogonTime;
    BYTE Status[1012];  /* PROTOCOLSTATUS */
    WCHAR Domain[18];
    WCHAR UserName[21];
    LARGE_INTEGER CurrentTime;
} station_information;
C_ASSERT( sizeof(station_information) == sizeof(WINSTATIONINFORMATIONW) );
C_ASSERT( offsetof(station_information, LogonId) == offsetof(WINSTATIONINFORMATIONW, LogonId) );

/* win4wine: in Windows 7's shell, the session of the Linux user's, at the
 * console: its User Accounts asks whether an account it deletes is logged on. */
static BOOL own_session( void )
{
    return win4wine_shell() == WIN4WINE_SHELL_WIN7;
}

BOOLEAN WINAPI WinStationQueryInformationW( HANDLE server, ULONG logon_id, WINSTATIONINFOCLASS class,
                                            void *info, ULONG len, ULONG *ret_len )
{
    DWORD session = 0, size;

    if (own_session() && class == WinStationInformation)
    {
        station_information *station = info;
        FILETIME now;

        TRACE( "%p %lu WinStationInformation\n", server, logon_id );
        ProcessIdToSessionId( GetCurrentProcessId(), &session );
        if (logon_id != session && logon_id != LOGONID_CURRENT)
        {
            SetLastError( ERROR_CTX_WINSTATION_NOT_FOUND );
            return FALSE;
        }
        if (!info || len < sizeof(*station))
        {
            SetLastError( ERROR_INSUFFICIENT_BUFFER );
            return FALSE;
        }
        memset( station, 0, sizeof(*station) );
        station->ConnectState = State_Active;
        lstrcpyW( station->WinStationName, L"Console" );
        station->LogonId = session;
        size = ARRAY_SIZE(station->Domain);
        GetComputerNameW( station->Domain, &size );
        size = ARRAY_SIZE(station->UserName);
        GetUserNameW( station->UserName, &size );
        GetSystemTimeAsFileTime( &now );
        station->CurrentTime.u.LowPart = now.dwLowDateTime;
        station->CurrentTime.u.HighPart = now.dwHighDateTime;
        if (ret_len) *ret_len = sizeof(*station);
        return TRUE;
    }
    FIXME( "%p %lu %u %p %lu %p\n", server, logon_id, class, info, len, ret_len );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

BOOLEAN WINAPI WinStationRegisterConsoleNotification( HANDLE server, HWND hwnd, ULONG flags )
{
    FIXME( "%p %p 0x%lx\n", server, hwnd, flags );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

BOOLEAN WINAPI WinStationUnRegisterConsoleNotification( HANDLE server, HWND hwnd )
{
    FIXME( "%p %p\n", server, hwnd );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

BOOLEAN WINAPI WinStationGetAllProcesses( HANDLE server, ULONG level,
                                          ULONG *process_count, PTS_ALL_PROCESSES_INFO *info )
{
    FIXME( "%p %lu %p %p\n", server, level, process_count, info );
    *process_count = 0;
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

BOOLEAN WINAPI WinStationGetProcessSid( HANDLE server, ULONG process_id, FILETIME process_start_time,
                                        PVOID process_user_sid, PULONG sid_size )
{
    FIXME( "(%p, %ld, %I64x, %p, %p): stub\n", server, process_id,
           ((UINT64)process_start_time.dwHighDateTime << 32) | process_start_time.dwLowDateTime,
           process_user_sid, sid_size);
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

BOOL WINAPI WinStationVirtualOpen( PVOID a, PVOID b, PVOID c )
{
    FIXME( "%p %p %p\n", a, b, c );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

BOOLEAN WINAPI WinStationEnumerateW( HANDLE server, PSESSIONIDW *sessionids, ULONG *count )
{
    if (own_session() && sessionids && count)
    {
        SESSIONIDW *id = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*id) );

        TRACE( "%p: the console\n", server );
        if (!id)
        {
            SetLastError( ERROR_NOT_ENOUGH_MEMORY );
            return FALSE;
        }
        ProcessIdToSessionId( GetCurrentProcessId(), &id->SessionId );
        lstrcpyW( id->WinStationName, L"Console" );
        id->State = State_Active;
        *sessionids = id;
        *count = 1;
        return TRUE;
    }
    FIXME( "%p %p %p\n", server, sessionids, count );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

/* TS_COUNTER, as System Informer's phnt (winsta.h) has it. */
typedef struct
{
    DWORD id;
    BOOLEAN result;
    DWORD value;
    LARGE_INTEGER start_time;
} session_counter;

/* win4wine: how many sessions there are. Windows 7's Programs and Features asks
 * before it uninstalls a program, to warn if other users are logged on: there
 * is the one session, active. */
BOOLEAN WINAPI WinStationGetTermSrvCountersValue( HANDLE server, ULONG count, void *counters )
{
    session_counter *counter = counters;
    ULONG i;

    TRACE( "%p %lu %p\n", server, count, counters );
    if (server || !counters)
    {
        SetLastError( server ? ERROR_CALL_NOT_IMPLEMENTED : ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    for (i = 0; i < count; i++)
    {
        /* TERMSRV_TOTAL_SESSIONS 1, TERMSRV_CURRENT_ACTIVE_SESSIONS 4 */
        counter[i].value = counter[i].id == 1 || counter[i].id == 4;
        counter[i].result = TRUE;
    }
    return TRUE;
}

/* Windows 7's shell asks whether the session may be used remotely: it is local. */
BOOLEAN WINAPI WinStationIsSessionRemoteable( HANDLE server, ULONG logon_id, BOOLEAN *remoteable )
{
    TRACE( "%p %lu %p\n", server, logon_id, remoteable );
    if (remoteable) *remoteable = FALSE;
    return TRUE;
}

/* win4wine: in an external shell's session, disconnecting the console session
 * (Windows 7's Start menu "Switch User") locks the screen and shows the display
 * manager's logon screen: the session's supervisor reads the request (as
 * LockWorkStation's, patch user32-lock-work-station-request) and the lock screen switches to the logon
 * screen. As on Windows, it returns without waiting. */
static BOOL request_switch_user(void)
{
    WCHAR path[MAX_PATH];
    HANDLE file;
    DWORD written;
    BOOL ret;

    if (!win4wine_external_shell() || GetEnvironmentVariableW( L"WIN4WINE_LOCK_REQUEST", path, MAX_PATH ) - 1 >= MAX_PATH - 1)
        return FALSE;
    file = CreateFileW( path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
    if (file == INVALID_HANDLE_VALUE)
    {
        ERR( "cannot record the request in %s\n", debugstr_w(path) );
        return FALSE;
    }
    ret = WriteFile( file, "switch\n", 7, &written, NULL );
    CloseHandle( file );
    return ret;
}

BOOLEAN WINAPI WinStationDisconnect( HANDLE server, ULONG logon_id, BOOLEAN wait )
{
    TRACE( "%p %lu %d\n", server, logon_id, wait );
    if (!server && logon_id == LOGONID_CURRENT
        && request_switch_user())
        return TRUE;
    FIXME( "%p %lu %d: not supported\n", server, logon_id, wait );
    SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
    return FALSE;
}

BOOLEAN WINAPI WinStationFreeMemory( void *memory )
{
    TRACE( "%p\n", memory );
    HeapFree( GetProcessHeap(), 0, memory );
    return TRUE;
}
