/*
 * TCP/IP driver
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

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "ddk/wdm.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(tcpip);

/* The host's network stack carries Wine's TCP/IP: there is nothing for
 * this driver to do. It runs as the Tcpip service, as Windows' does, for
 * the programs that look at whether TCP/IP is loaded: Windows XP's TCP/IP
 * settings (netcfgx.dll) ask for a restart to apply a new address when
 * it is not. */

static void WINAPI driver_unload( DRIVER_OBJECT *driver )
{
    TRACE( "(%p)\n", driver );
}

NTSTATUS WINAPI DriverEntry( DRIVER_OBJECT *driver, UNICODE_STRING *path )
{
    TRACE( "(%p, %s)\n", driver, debugstr_w(path->Buffer) );

    driver->DriverUnload = driver_unload;
    return STATUS_SUCCESS;
}
