/*
 * Windows Audio service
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

/* Windows' audio service (AudioSrv) runs the audio engine. In Wine,
 * mmdevapi and the audio drivers do that inside each process, so the
 * service only says that audio is available: programs such as Windows 7's
 * notification area volume ask whether it runs. */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "winsvc.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(audiosrv);

static SERVICE_STATUS_HANDLE service_handle;
static HANDLE stop_event;

static void set_state( DWORD state, DWORD controls )
{
    SERVICE_STATUS status = { 0 };

    status.dwServiceType      = SERVICE_WIN32_SHARE_PROCESS;
    status.dwCurrentState     = state;
    status.dwControlsAccepted = controls;
    SetServiceStatus( service_handle, &status );
}

static DWORD WINAPI service_handler( DWORD ctrl, DWORD event_type, void *event_data, void *context )
{
    switch (ctrl)
    {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        TRACE( "shutting down\n" );
        set_state( SERVICE_STOP_PENDING, 0 );
        SetEvent( stop_event );
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        set_state( SERVICE_RUNNING, SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN );
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

/***********************************************************************
 *		ServiceMain (audiosrv.@)
 */
void WINAPI ServiceMain( DWORD argc, WCHAR **argv )
{
    TRACE( "starting service\n" );

    stop_event = CreateEventW( NULL, TRUE, FALSE, NULL );
    if (!(service_handle = RegisterServiceCtrlHandlerExW( L"AudioSrv", service_handler, NULL )))
        return;

    set_state( SERVICE_RUNNING, SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN );
    WaitForSingleObject( stop_event, INFINITE );
    set_state( SERVICE_STOPPED, 0 );
    CloseHandle( stop_event );
    TRACE( "service stopped\n" );
}
