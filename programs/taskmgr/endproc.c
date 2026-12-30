/*
 *  ReactOS Task Manager
 *
 *  endproc.c
 *
 *  Copyright (C) 1999 - 2001  Brian Palmer  <brianp@reactos.org>
 *  Copyright (C) 2008  Vladimir Pankratov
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

#include <stdio.h>
#include <stdlib.h>

#include <windows.h>
#include <commctrl.h>
#include <winnt.h>

#include "taskmgr.h"
#include "perfdata.h"

static WCHAR wszWarnMsg[511];
static WCHAR wszWarnTitle[255];
static WCHAR wszUnable2Terminate[255];

static void load_message_strings(void)
{
    LoadStringW(hInst, IDS_TERMINATE_MESSAGE, wszWarnMsg, ARRAY_SIZE(wszWarnMsg));
    LoadStringW(hInst, IDS_TERMINATE_UNABLE2TERMINATE, wszUnable2Terminate, ARRAY_SIZE(wszUnable2Terminate));
    LoadStringW(hInst, IDS_WARNING_TITLE, wszWarnTitle, ARRAY_SIZE(wszWarnTitle));
}

/* End the process of DATA; FALSE with the last error set if that fails. */
static BOOL end_process(const PERFDATA *data)
{
    HANDLE hProcess;
    DWORD error;
    BOOL ret;

    if (data->Unix)
    {
        SYSTEM_WINE_UNIX_PROCESS process = {0};
        NTSTATUS status;

        process.ProcessId = data->ProcessId;
        process.StartTime = data->UnixStartTime;
        status = NtSetSystemInformation(SystemWineUnixProcessInformation, &process, sizeof(process));
        if (status) SetLastError(RtlNtStatusToDosError(status));
        return !status;
    }

    if (!(hProcess = OpenProcess(PROCESS_TERMINATE, FALSE, data->ProcessId))) return FALSE;
    ret = TerminateProcess(hProcess, 1);
    error = GetLastError();
    CloseHandle(hProcess);
    SetLastError(error);
    return ret;
}

static void end_selected_process(BOOL tree)
{
    PERFDATA    *list, data;
    ULONG        i, j, count = 1, total;
    WCHAR        wstrErrorText[256];

    load_message_strings();

    /* The list goes on changing under the question */
    if (!ProcessPage_GetSelected(&data) || !data.ProcessId)
        return;

    if (MessageBoxW(hMainWnd, wszWarnMsg, wszWarnTitle, MB_YESNO|MB_ICONWARNING) != IDYES)
        return;

    total = PerfDataGetProcessCount();
    if (!(list = HeapAlloc(GetProcessHeap(), 0, (total + 1) * sizeof(*list))))
        return;
    list[0] = data;
    /* its children, then theirs */
    for (i = 0; tree && i < count; i++)
        for (j = 0; count <= total && PerfDataGetProcess(j, &list[count]); j++)
        {
            ULONG k;

            if (list[count].Unix != list[i].Unix || list[count].ParentProcessId != list[i].ProcessId) continue;
            for (k = 0; k < count; k++) if (list[k].ProcessId == list[count].ProcessId) break;
            if (k == count) count++;
        }

    if (!end_process(&list[0]))
    {
        GetLastErrorText(wstrErrorText, ARRAY_SIZE(wstrErrorText));
        MessageBoxW(hMainWnd, wstrErrorText,wszUnable2Terminate, MB_OK|MB_ICONSTOP);
    }
    else
        for (i = 1; i < count; i++) end_process(&list[i]);
    HeapFree(GetProcessHeap(), 0, list);

    PostMessageW(hMainWnd, WM_COMMAND, ID_VIEW_REFRESH, 0);
}

void ProcessPage_OnEndProcess(void)
{
    end_selected_process(FALSE);
}

void ProcessPage_OnEndProcessTree(void)
{
    end_selected_process(TRUE);
}
