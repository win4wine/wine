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

#include "ntstatus.h"
#define WIN32_NO_STATUS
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

/* win4wine: the user of a Linux process, which Task Manager has among the others
 * (ntdll adds them for it). Those of the system without an account here run as
 * Windows' services do: root is SYSTEM, the others LOCAL SERVICE. */
static BOOL get_unix_process_user( ULONG id, TOKEN_USER *user, DWORD size )
{
    static CRITICAL_SECTION section = { NULL, -1, 0, 0, 0, 0 };
    static SYSTEM_WINE_UNIX_PROCESS *processes;
    static ULONG count, last_tick;
    SYSTEM_WINE_UNIX_PROCESS process = { 0 };
    ULONG i, len = 0x10000;
    NTSTATUS status;
    HANDLE token;
    DWORD domain_len, sid_len = size - sizeof(*user);
    SID_NAME_USE use;
    WCHAR domain[256];
    BOOL ret;

    if (!win4wine_external_shell()) return FALSE;
    if (id >= 0x40000000) id -= 0x40000000; /* where a Windows process has the same */

    EnterCriticalSection( &section );
    /* it asks for one after the other */
    if (!processes || GetTickCount() - last_tick > 500)
    {
        count = 0;
        do
        {
            HeapFree( GetProcessHeap(), 0, processes );
            len *= 2;
            if (!(processes = HeapAlloc( GetProcessHeap(), 0, len ))) break;
            status = NtQuerySystemInformation( SystemWineUnixProcessInformation, processes, len, &i );
            if (!status) count = i / sizeof(*processes);
        } while (status == STATUS_INFO_LENGTH_MISMATCH && len < 0x4000000);
        last_tick = GetTickCount();
    }
    for (i = 0; i < count; i++) if (processes[i].ProcessId == id) process = processes[i];
    LeaveCriticalSection( &section );
    if (!process.ProcessId) return FALSE;

    if (process.OwnUser)
    {
        if (!OpenProcessToken( GetCurrentProcess(), TOKEN_QUERY, &token )) return FALSE;
        ret = GetTokenInformation( token, TokenUser, user, size, &len );
        CloseHandle( token );
        return ret;
    }
    user->User.Sid = user + 1;
    domain_len = ARRAY_SIZE(domain);
    if (!wcscmp( process.UserName, L"root" ))
        return CreateWellKnownSid( WinLocalSystemSid, NULL, user->User.Sid, &sid_len );
    if (LookupAccountNameW( NULL, process.UserName, user->User.Sid, &sid_len, domain, &domain_len, &use ) &&
        use == SidTypeUser)
        return TRUE;
    sid_len = size - sizeof(*user);
    return CreateWellKnownSid( WinLocalServiceSid, NULL, user->User.Sid, &sid_len );
}

BOOLEAN WINAPI WinStationGetProcessSid( HANDLE server, ULONG process_id, FILETIME process_start_time,
                                        PVOID process_user_sid, PULONG sid_size )
{
    char buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    TOKEN_USER *user = (TOKEN_USER *)buffer;
    HANDLE process, token;
    DWORD len, size = 0;
    BOOL ret = FALSE;

    TRACE( "(%p, %ld, %I64x, %p, %p)\n", server, process_id,
           ((UINT64)process_start_time.dwHighDateTime << 32) | process_start_time.dwLowDateTime,
           process_user_sid, sid_size);

    if (server)
    {
        SetLastError( ERROR_CALL_NOT_IMPLEMENTED );
        return FALSE;
    }
    if ((process = OpenProcess( PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id )))
    {
        if (OpenProcessToken( process, TOKEN_QUERY, &token ))
        {
            ret = GetTokenInformation( token, TokenUser, buffer, sizeof(buffer), &len );
            CloseHandle( token );
        }
        CloseHandle( process );
    }
    if (!ret && !get_unix_process_user( process_id, user, sizeof(buffer) ))
    {
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }
    size = GetLengthSid( user->User.Sid );
    len = sid_size ? *sid_size : 0;
    if (sid_size) *sid_size = size;
    if (!process_user_sid || len < size)
    {
        SetLastError( ERROR_INSUFFICIENT_BUFFER );
        return FALSE;
    }
    return CopySid( len, process_user_sid, user->User.Sid );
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
