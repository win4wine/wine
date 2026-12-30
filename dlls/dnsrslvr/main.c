/*
 * DNS Client service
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
#include "winsvc.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(dnsrslvr);

/* Windows' DNS Client service caches names and takes new DNS settings
 * (SERVICE_CONTROL_PARAMCHANGE) from the network settings. Wine's names
 * are resolved by the host, which reads its own settings: the service
 * has nothing to do but be there. Windows XP's TCP/IP settings
 * (netcfgx.dll) ask for a restart to apply a new address when it is
 * missing; a stopped service is fine. */

static SERVICE_STATUS_HANDLE service_handle;
static HANDLE stop_event;

static void set_state( DWORD state )
{
    SERVICE_STATUS status = { 0 };

    status.dwServiceType  = SERVICE_WIN32_SHARE_PROCESS;
    status.dwCurrentState = state;
    if (state == SERVICE_RUNNING)
        status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_PARAMCHANGE;
    SetServiceStatus( service_handle, &status );
}

static DWORD WINAPI service_handler( DWORD ctrl, DWORD event_type, void *event_data, void *context )
{
    switch (ctrl)
    {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        TRACE( "shutting down\n" );
        set_state( SERVICE_STOP_PENDING );
        SetEvent( stop_event );
        return NO_ERROR;
    case SERVICE_CONTROL_PARAMCHANGE:
        TRACE( "settings changed\n" );
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        set_state( SERVICE_RUNNING );
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

/***********************************************************************
 *		ServiceMain (dnsrslvr.@)
 */
void WINAPI ServiceMain( DWORD argc, WCHAR **argv )
{
    TRACE( "starting service\n" );

    stop_event = CreateEventW( NULL, TRUE, FALSE, NULL );
    if (!(service_handle = RegisterServiceCtrlHandlerExW( L"Dnscache", service_handler, NULL ))) return;

    set_state( SERVICE_RUNNING );
    WaitForSingleObject( stop_event, INFINITE );
    set_state( SERVICE_STOPPED );
    CloseHandle( stop_event );
    TRACE( "service stopped\n" );
}
