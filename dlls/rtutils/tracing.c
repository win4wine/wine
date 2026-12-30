/*
 * Tracing API functions
 *
 * Copyright 2009 Alexander Scott-Johns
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
#include <stdio.h>

#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winuser.h"
#include "winnls.h"

#include "wine/debug.h"

#include "rtutils.h"

WINE_DEFAULT_DEBUG_CHANNEL(rtutils);

/******************************************************************************
 * TraceRegisterExW (RTUTILS.@)
 */
DWORD WINAPI TraceRegisterExW(LPCWSTR name, DWORD flags)
{
    FIXME("(%s, %lx): stub\n", debugstr_w(name), flags);
    return INVALID_TRACEID;
}

/******************************************************************************
 * TraceRegisterExA (RTUTILS.@)
 *
 * See TraceRegisterExW.
 */
DWORD WINAPI TraceRegisterExA(LPCSTR name, DWORD flags)
{
    DWORD id;
    int lenW = MultiByteToWideChar(CP_ACP, 0, name, -1, NULL, 0);
    WCHAR* nameW = HeapAlloc(GetProcessHeap(), 0, lenW * sizeof(WCHAR));
    if (!nameW)
    {
        SetLastError(ERROR_OUTOFMEMORY);
        return INVALID_TRACEID;
    }
    MultiByteToWideChar(CP_ACP, 0, name, -1, nameW, lenW);
    id = TraceRegisterExW(nameW, flags);
    HeapFree(GetProcessHeap(), 0, nameW);
    return id;
}

/* win4wine: the rest of the tracing API, which Windows XP's network
 * connections (netshell.dll and its 802.1X DLLs) call. Tracing goes to the
 * rtutils debug channel; TraceRegisterEx gives no trace ID, so nothing is
 * kept. */

/******************************************************************************
 * TraceDeregisterW (RTUTILS.@)
 */
DWORD WINAPI TraceDeregisterW(DWORD id)
{
    TRACE("(%lu)\n", id);
    return NO_ERROR;
}

/******************************************************************************
 * TraceDeregisterA (RTUTILS.@)
 */
DWORD WINAPI TraceDeregisterA(DWORD id)
{
    return TraceDeregisterW(id);
}

/******************************************************************************
 * TraceDeregisterExW (RTUTILS.@)
 */
DWORD WINAPI TraceDeregisterExW(DWORD id, DWORD flags)
{
    TRACE("(%lu, %lx)\n", id, flags);
    return NO_ERROR;
}

/******************************************************************************
 * TraceDeregisterExA (RTUTILS.@)
 */
DWORD WINAPI TraceDeregisterExA(DWORD id, DWORD flags)
{
    return TraceDeregisterExW(id, flags);
}

/******************************************************************************
 * TraceVprintfExW (RTUTILS.@)
 */
DWORD WINAPI TraceVprintfExW(DWORD id, DWORD flags, LPCWSTR format, va_list args)
{
    if (TRACE_ON(rtutils) && format)
    {
        WCHAR text[1024];
        _vsnwprintf(text, ARRAY_SIZE(text) - 1, format, args);
        text[ARRAY_SIZE(text) - 1] = 0;
        TRACE("%lu %lx: %s\n", id, flags, debugstr_w(text));
    }
    return 0;
}

/******************************************************************************
 * TraceVprintfExA (RTUTILS.@)
 */
DWORD WINAPI TraceVprintfExA(DWORD id, DWORD flags, LPCSTR format, va_list args)
{
    if (TRACE_ON(rtutils) && format)
    {
        char text[1024];
        vsnprintf(text, sizeof(text), format, args);
        TRACE("%lu %lx: %s\n", id, flags, debugstr_a(text));
    }
    return 0;
}

/******************************************************************************
 * TracePrintfExW (RTUTILS.@)
 */
DWORD WINAPIV TracePrintfExW(DWORD id, DWORD flags, LPCWSTR format, ...)
{
    va_list args;
    DWORD ret;
    va_start(args, format);
    ret = TraceVprintfExW(id, flags, format, args);
    va_end(args);
    return ret;
}

/******************************************************************************
 * TracePrintfExA (RTUTILS.@)
 */
DWORD WINAPIV TracePrintfExA(DWORD id, DWORD flags, LPCSTR format, ...)
{
    va_list args;
    DWORD ret;
    va_start(args, format);
    ret = TraceVprintfExA(id, flags, format, args);
    va_end(args);
    return ret;
}

/******************************************************************************
 * TracePrintfW (RTUTILS.@)
 */
DWORD WINAPIV TracePrintfW(DWORD id, LPCWSTR format, ...)
{
    va_list args;
    DWORD ret;
    va_start(args, format);
    ret = TraceVprintfExW(id, 0, format, args);
    va_end(args);
    return ret;
}

/******************************************************************************
 * TracePrintfA (RTUTILS.@)
 */
DWORD WINAPIV TracePrintfA(DWORD id, LPCSTR format, ...)
{
    va_list args;
    DWORD ret;
    va_start(args, format);
    ret = TraceVprintfExA(id, 0, format, args);
    va_end(args);
    return ret;
}

/******************************************************************************
 * TracePutsExW (RTUTILS.@)
 */
DWORD WINAPI TracePutsExW(DWORD id, DWORD flags, LPCWSTR text)
{
    TRACE("%lu %lx: %s\n", id, flags, debugstr_w(text));
    return 0;
}

/******************************************************************************
 * TracePutsExA (RTUTILS.@)
 */
DWORD WINAPI TracePutsExA(DWORD id, DWORD flags, LPCSTR text)
{
    TRACE("%lu %lx: %s\n", id, flags, debugstr_a(text));
    return 0;
}
