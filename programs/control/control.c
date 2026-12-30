/*
 *   Start a control panel applet or open the control panel window
 *
 *   Copyright (C) 1998 by Marcel Baur <mbaur@g26.ethz.ch>
 *   Copyright 2010 Detlef Riekenberg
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

#define WIN32_LEAN_AND_MEAN

#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <windows.h>
#include <objbase.h>
#include <commctrl.h>
#include <shellapi.h>
#include <cpl.h>
#include "wine/win4wine.h"


extern void WINAPI Control_RunDLLW(HWND hWnd, HINSTANCE hInst, LPCWSTR cmd, DWORD nCmdShow);

/* In the XP shell's session an applet runs as the shell runs it from the
 * desktop and Control Panel: "C:\windows\rundll32.exe
 * C:\windows\system32\shell32.dll,Control_RunDLL APPLET", which is XP's
 * 32-bit shell32 with XP's comctl32 beside it, so that "control desk.cpl"
 * opens XP's Display Properties and not Wine's 64-bit desk.cpl. XP's
 * control.exe hands its applets to rundll32 too. FALSE when there is no
 * such rundll32. */
static BOOL launch_in_shell(LPCWSTR what)
{
    static const WCHAR rundll32[] = L"\\rundll32.exe";
    WCHAR path[MAX_PATH], shell32[MAX_PATH], *cmdline;
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    UINT length;
    BOOL ok;

    /* Windows 2000's shell runs its applets in its own copy of rundll32 (prefix/win2k.py). */
    if (win4wine_shell() == WIN4WINE_SHELL_WIN2K) lstrcpyW(path, L"C:\\\\win2k\\\\win2k-rundll32.exe");
    else
    {
        if (win4wine_shell() != WIN4WINE_SHELL_XP) return FALSE;
        length = GetWindowsDirectoryW(path, ARRAY_SIZE(path));
        if (!length || length + ARRAY_SIZE(rundll32) > ARRAY_SIZE(path)) return FALSE;
        lstrcatW(path, rundll32);
    }
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return FALSE;
    length = GetSystemDirectoryW(shell32, ARRAY_SIZE(shell32));
    if (!length || length + 12 > ARRAY_SIZE(shell32)) return FALSE;
    lstrcatW(shell32, L"\\shell32.dll");
    if (!(cmdline = HeapAlloc(GetProcessHeap(), 0, (lstrlenW(path) + lstrlenW(shell32) + lstrlenW(what) + 32) * sizeof(WCHAR))))
        return FALSE;
    wsprintfW(cmdline, L"\"%s\" %s,Control_RunDLL %s", path, shell32, what);
    ok = CreateProcessW(path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process);
    HeapFree(GetProcessHeap(), 0, cmdline);
    if (!ok) return FALSE;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return TRUE;
}

static void launch(LPCWSTR what)
{
  if (*what && launch_in_shell(what)) ExitProcess(0);
  Control_RunDLLW(GetDesktopWindow(), 0, what, SW_SHOW);
  ExitProcess(0);
}

/* XP's "control userpasswords2" runs netplwiz.dll's UsersRunDll in rundll32.
 * XP's netplwiz.dll is 32-bit, so a 64-bit control.exe starts the 32-bit
 * rundll32 too. */
static void launch_user_accounts(void)
{
    static const WCHAR rundll32[] = L"\\rundll32.exe";
    WCHAR path[MAX_PATH], cmdline[MAX_PATH + 40];
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION process;
    UINT length = GetSystemWow64DirectoryW(path, ARRAY_SIZE(path));

    if (!length) length = GetSystemDirectoryW(path, ARRAY_SIZE(path));
    if (!length || length + ARRAY_SIZE(rundll32) > ARRAY_SIZE(path)) ExitProcess(1);
    lstrcatW(path, rundll32);
    wsprintfW(cmdline, L"\"%s\" netplwiz.dll,UsersRunDll", path);
    if (!CreateProcessW(path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process)) ExitProcess(1);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    ExitProcess(0);
}

/* In the XP and ReactOS shells' sessions, "control" alone and "control
 * printers" open Control Panel and its Printers folder (Printers and Faxes)
 * in the shell, as on XP: explorer.exe hands folders to the shell's own
 * explorer (WIN4WINE_FOLDER_SHELL). */
static BOOL shell_folders(void)
{
    return win4wine_shell() == WIN4WINE_SHELL_XP || win4wine_shell() == WIN4WINE_SHELL_REACTOS ||
           win4wine_shell() == WIN4WINE_SHELL_WIN2K;
}

static void launch_folder(const WCHAR *folder)
{
    ExitProcess((INT_PTR)ShellExecuteW(NULL, NULL, L"explorer.exe", folder, NULL, SW_SHOWNORMAL) > 32 ? 0 : 1);
}

#define CONTROL_PANEL L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::{21EC2020-3AEA-1069-A2DD-08002B30309D}"

/* In the Windows 7 shell's session, "control system" (the Computer's
 * Properties in the Start menu) opens Windows 7's System page in the shell's
 * Control Panel window, as on Windows 7, when its systemcpl.dll is there. */
static void launch_system_page(void)
{
    WCHAR path[MAX_PATH];
    UINT length = GetSystemDirectoryW(path, ARRAY_SIZE(path));

    if (win4wine_shell() != WIN4WINE_SHELL_WIN7) return;
    if (!length || length + ARRAY_SIZE(L"\\systemcpl.dll") > ARRAY_SIZE(path)) return;
    lstrcatW(path, L"\\systemcpl.dll");
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return;
    launch_folder(L"shell:::{BB06C0E4-D293-4f75-8A90-CB05B6477EEE}");
}

/* In the Windows 7 shell's session, "control /name NAME [/page PAGE]" opens
 * the Control Panel item with that canonical name (Windows 7's network flyout
 * opens Microsoft.NetworkAndSharingCenter so) with the Open Control Panel
 * object (IOpenControlPanel, documented in the Windows SDK). */
typedef struct IOpenControlPanel IOpenControlPanel;
typedef struct IOpenControlPanelVtbl
{
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IOpenControlPanel *iface, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(IOpenControlPanel *iface);
    ULONG (STDMETHODCALLTYPE *Release)(IOpenControlPanel *iface);
    HRESULT (STDMETHODCALLTYPE *Open)(IOpenControlPanel *iface, const WCHAR *name, const WCHAR *page, IUnknown *site);
} IOpenControlPanelVtbl;
struct IOpenControlPanel { const IOpenControlPanelVtbl *lpVtbl; };

static const CLSID CLSID_OpenControlPanel = {0x06622d85, 0x6856, 0x4460, {0x8d, 0xe1, 0xa8, 0x19, 0x21, 0xb4, 0x1c, 0x4b}};
static const IID IID_IOpenControlPanel = {0xd11ad862, 0x66de, 0x4df4, {0xbf, 0x6c, 0x1f, 0x56, 0x21, 0x99, 0x6a, 0xf1}};

static HRESULT open_item(const WCHAR *name, const WCHAR *page)
{
    IOpenControlPanel *panel;
    HRESULT hr;

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    hr = CoCreateInstance(&CLSID_OpenControlPanel, NULL, CLSCTX_INPROC_SERVER, &IID_IOpenControlPanel,
                          (void **)&panel);
    if (SUCCEEDED(hr))
    {
        hr = panel->lpVtbl->Open(panel, name, page, NULL);
        panel->lpVtbl->Release(panel);
    }
    CoUninitialize();
    return hr;
}

static void launch_by_name(const WCHAR *cmdline)
{
    WCHAR **argv;
    const WCHAR *name = NULL, *page = NULL;
    HRESULT hr;
    int argc, i;

    if (win4wine_shell() != WIN4WINE_SHELL_WIN7) return;
    if (!(argv = CommandLineToArgvW(cmdline, &argc))) return;
    for (i = 0; i + 1 < argc; i += 2)
    {
        if (!lstrcmpiW(argv[i], L"/name")) name = argv[i + 1];
        else if (!lstrcmpiW(argv[i], L"/page")) page = argv[i + 1];
        else break;
    }
    if (name && i == argc)
    {
        hr = open_item(name, page);
        LocalFree(argv);
        ExitProcess(SUCCEEDED(hr) ? 0 : 1);
    }
    LocalFree(argv);
}

/* In the Windows 7 shell's session, Wine's shell32 hands an applet that needs
 * Windows 7's shell32 to "control /applet INDEX "FILE" PARAMETERS" in the copy
 * of this program that gets Windows 7's DLLs (C:\\w7\\w7-control.exe):
 * desk.cpl opening a .theme or .themepack file, whose themeui.dll creates
 * classes that only Windows 7's shell32 has. The applet runs here as
 * Control_RunDLL runs it in Windows 7 (CPL_STARTWPARMSW, CPL_STARTWPARMSA,
 * then CPL_DBLCLK); Windows 7's own Control_RunDLL loads no applet in Wine. */
static const WCHAR theme_listener[] = L"PersonalizationThemeChangeListener";

static void launch_applet(const WCHAR *cmdline)
{
    HWND listener = NULL;
    BOOL theme;
    APPLET_PROC proc;
    WCHAR file[MAX_PATH];
    const WCHAR *p = cmdline + 7, *end;
    CPLINFO info = { 0 };
    HMODULE module;
    BOOL handled = FALSE;
    int index, count;

    index = wcstol(p, (WCHAR **)&p, 10);
    while (*p == ' ') p++;
    if (*p++ != '"' || !(end = wcschr(p, '"')) || end - p >= MAX_PATH) ExitProcess(1);
    memcpy(file, p, (end - p) * sizeof(WCHAR));
    file[end - p] = 0;
    for (p = end + 1; *p == ' '; p++);

    if (!(module = LoadLibraryW(file)) || !(proc = (APPLET_PROC)GetProcAddress(module, "CPlApplet")))
        ExitProcess(1);
    if (!proc(NULL, CPL_INIT, 0, 0)) ExitProcess(1);
    count = proc(NULL, CPL_GETCOUNT, 0, 0);
    if (index < 0 || index >= count) index = 0;
    proc(NULL, CPL_INQUIRE, index, (LPARAM)&info);
    /* desk.cpl hands a theme file to the open Personalization page and waits
     * until that has applied it. Without one it opens the page with the theme
     * and returns at once: have the page first. */
    if ((theme = !!wcsstr(p, L"/Action:OpenTheme")) && !FindWindowW(theme_listener, NULL) &&
        SUCCEEDED(open_item(L"Microsoft.Personalization", NULL)))
    {
        DWORD start = GetTickCount();
        while (!FindWindowW(theme_listener, NULL) && GetTickCount() - start < 15000) Sleep(20);
    }
    if (*p)
    {
        handled = proc(NULL, CPL_STARTWPARMSW, index, (LPARAM)p);
        if (!handled)
        {
            int len = WideCharToMultiByte(CP_ACP, 0, p, -1, NULL, 0, NULL, NULL);
            char *params = malloc(len);

            if (params)
            {
                WideCharToMultiByte(CP_ACP, 0, p, -1, params, len, NULL, NULL);
                handled = proc(NULL, CPL_STARTWPARMSA, index, (LPARAM)params);
                free(params);
            }
        }
    }
    if (!handled) proc(NULL, CPL_DBLCLK, index, info.lData);
    /* The page had the theme's own notification (WM_SETTINGCHANGE) while it
     * was applying it, and kept the row with the background, the color and the
     * sounds of the theme before. Posted: it comes after the messages that end
     * the applying. */
    if (theme)
        while ((listener = FindWindowExW(NULL, listener, theme_listener, NULL)))
            PostMessageW(listener, WM_THEMECHANGED, 0, 0);
    proc(NULL, CPL_STOP, index, info.lData);
    proc(NULL, CPL_EXIT, 0, 0);
    FreeLibrary(module);
    ExitProcess(0);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpszCmdLine, INT nCmdShow)
{
    InitCommonControls();

    if (win4wine_shell() == WIN4WINE_SHELL_WIN7 && !wcsnicmp(lpszCmdLine, L"/applet ", 8))
        launch_applet(lpszCmdLine);

    /* no parameters - pop up whole "Control Panel" by default */
    if (!*lpszCmdLine) {
        if (shell_folders()) launch_folder(CONTROL_PANEL);
        if (win4wine_shell() == WIN4WINE_SHELL_WIN7)
            launch_folder(L"shell:::{26EE0668-A00A-44D7-9371-BEB064C98683}");
        launch(lpszCmdLine);
    }

    if (!wcsnicmp(lpszCmdLine, L"/name", 5))
        launch_by_name(lpszCmdLine);

    if (win4wine_external_shell() && !lstrcmpiW(lpszCmdLine, L"USERPASSWORDS2"))
        launch_user_accounts();

    /* check for optional parameter */
    if (!lstrcmpiW(lpszCmdLine, L"COLOR"))
        launch(L"desk.cpl,,2");
    if (!lstrcmpiW(lpszCmdLine, L"DATE/TIME"))
        launch(L"timedate.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"DESKTOP"))
        launch(L"desk.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"INTERNATIONAL"))
        launch(L"intl.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"KEYBOARD"))
        launch(L"main.cpl @1");
    if (!lstrcmpiW(lpszCmdLine, L"MOUSE"))
        launch(L"main.cpl");
    if (!lstrcmpiW(lpszCmdLine, L"SYSTEM"))
        launch_system_page();
    if (!lstrcmpiW(lpszCmdLine, L"PORTS"))
        launch(L"sysdm.cpl,,1");
    if (!lstrcmpiW(lpszCmdLine, L"PRINTERS"))
    {
        if (shell_folders()) launch_folder(CONTROL_PANEL L"\\::{2227A280-3AEA-1069-A2DE-08002B30309D}");
        if (win4wine_shell() == WIN4WINE_SHELL_WIN7)
            launch_folder(L"shell:::{A8A91A66-3A7D-4424-8D24-04E180695C7A}");
        launch(L"main.cpl @2");
    }

    /* try to launch if a .cpl file is given directly */
    launch(lpszCmdLine);
    return 0;
}
