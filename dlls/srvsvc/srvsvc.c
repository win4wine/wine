/*
 * LanmanServer and LanmanWorkstation Services
 *
 * Copyright 2022 Dmitry Timoshkov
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
#include <stdlib.h>
#include <wchar.h>

#include "windef.h"
#include "winbase.h"
#include "winsvc.h"
#include "winreg.h"
#include "lm.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(lanman);

/* win4wine: the Workstation service (LanmanWorkstation) too, which does
 * nothing more either; each its own state, in case they share a process. */
struct service
{
    const WCHAR *name;
    SERVICE_STATUS_HANDLE handle;
    HANDLE done_event;
};

static struct service services[] = {{L"LanmanServer"}, {L"LanmanWorkstation"}};

static void svc_update_status(struct service *service, DWORD state)
{
    SERVICE_STATUS status;

    status.dwServiceType = SERVICE_WIN32;
    status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    status.dwWin32ExitCode = 0;
    status.dwServiceSpecificExitCode = 0;
    status.dwCheckPoint = 0;
    status.dwWaitHint = 0;
    status.dwCurrentState = state;

    SetServiceStatus(service->handle, &status);
}

static DWORD WINAPI svc_handler(DWORD control, DWORD type, void *data, void *context)
{
    struct service *service = context;

    TRACE("%s %#lx\n", debugstr_w(service->name), control);

    switch (control)
    {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        svc_update_status(service, SERVICE_STOP_PENDING);
        SetEvent(service->done_event);
        break;

    default:
        svc_update_status(service, SERVICE_RUNNING);
        break;
    }
    return NO_ERROR;
}

/* win4wine: the computer's description where programs write it themselves.
 * ReactOS's System Properties (netid.dll) reads and writes the registry's
 * srvcomment, as the Server service keeps it, where XP's calls
 * NetServerSetInfo, which sets the Linux system's (patch dlls-computer-name-to-linux). In the
 * session (WIN4WINE_SETTINGS), the registry starts with the Linux system's
 * description; a new one written there goes to NetServerSetInfo, and back to
 * the Linux system's when that fails (no password given). */
#define SERVER_PARAMETERS L"System\\CurrentControlSet\\Services\\LanmanServer\\Parameters"

static WCHAR *registry_comment(HKEY key)
{
    DWORD size = 0;
    WCHAR *ret;

    if (RegGetValueW(key, NULL, L"srvcomment", RRF_RT_REG_SZ, NULL, NULL, &size) ||
        !(ret = malloc(size)))
        return NULL;
    if (RegGetValueW(key, NULL, L"srvcomment", RRF_RT_REG_SZ, NULL, ret, &size))
    {
        free(ret);
        return NULL;
    }
    return ret;
}

/* Make the registry's description the system's, unless it is already. */
static void sync_comment(HKEY key)
{
    SERVER_INFO_101 *info = NULL;
    const WCHAR *system = L"";
    WCHAR *registry = registry_comment(key);

    if (!NetServerGetInfo(NULL, 101, (BYTE **)&info) && info->sv101_comment) system = info->sv101_comment;
    if (!registry || wcscmp(registry, system))
        RegSetValueExW(key, L"srvcomment", 0, REG_SZ, (const BYTE *)system, (lstrlenW(system) + 1) * sizeof(WCHAR));
    NetApiBufferFree(info);
    free(registry);
}

static DWORD WINAPI comment_thread(void *arg)
{
    HANDLE changed = CreateEventW(NULL, FALSE, FALSE, NULL);
    SERVER_INFO_1005 set;
    HKEY key;

    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, SERVER_PARAMETERS, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, NULL))
        return 0;
    sync_comment(key);
    for (;;)
    {
        WCHAR *registry;
        SERVER_INFO_101 *info = NULL;
        BOOL same;

        if (RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, changed, TRUE)) break;
        WaitForSingleObject(changed, INFINITE);
        if (!(registry = registry_comment(key))) continue;
        same = !NetServerGetInfo(NULL, 101, (BYTE **)&info) &&
               !wcscmp(registry, info->sv101_comment ? info->sv101_comment : L"");
        NetApiBufferFree(info);
        if (!same)
        {
            TRACE("description %s\n", debugstr_w(registry));
            set.sv1005_comment = registry;
            if (NetServerSetInfo(NULL, 1005, (BYTE *)&set, NULL)) sync_comment(key);
        }
        free(registry);
    }
    RegCloseKey(key);
    CloseHandle(changed);
    return 0;
}

static void watch_comment(void)
{
    static LONG started;
    HANDLE thread;

    if (!GetEnvironmentVariableW(L"WIN4WINE_SETTINGS", NULL, 0) || InterlockedExchange(&started, 1)) return;
    if ((thread = CreateThread(NULL, 0, comment_thread, NULL, 0, NULL))) CloseHandle(thread);
}

void WINAPI ServiceMain(DWORD argc, LPWSTR *argv)
{
    struct service *service = &services[0];
    unsigned int i;

    for (i = 0; argc && i < ARRAY_SIZE(services); i++)
        if (!wcsicmp(argv[0], services[i].name)) service = &services[i];

    TRACE("Starting %s\n", debugstr_w(service->name));

    service->handle = RegisterServiceCtrlHandlerExW(service->name, svc_handler, service);
    if (!service->handle)
    {
        ERR("RegisterServiceCtrlHandler error %ld\n", GetLastError());
        return;
    }

    svc_update_status(service, SERVICE_START_PENDING);
    service->done_event = CreateEventW(NULL, TRUE, FALSE, NULL);

    svc_update_status(service, SERVICE_RUNNING);
    watch_comment();
    WaitForSingleObject(service->done_event, INFINITE);
    CloseHandle(service->done_event);

    svc_update_status(service, SERVICE_STOPPED);

    TRACE("Exiting %s\n", debugstr_w(service->name));
}
