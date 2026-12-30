/*
 * PURPOSE: Load a DLL and run an entry point with the specified parameters
 *
 * Copyright 2002 Alberto Massari
 * Copyright 2001-2003 Aric Stewart for CodeWeavers
 * Copyright 2003 Mike McCormack for CodeWeavers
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
 *
 */

/*
 *
 *  rundll32 dllname,entrypoint [arguments]
 *
 *  Documentation for this utility found on KB Q164787
 *
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* Exclude rarely-used stuff from Windows headers */
#define WIN32_LEAN_AND_MEAN
#include "windows.h"
#include "cpl.h"
#include "wine/winbase16.h"
#include "wine/asm.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(rundll32);


#ifdef __i386__
/* wrapper for dlls that declare the entry point incorrectly */
extern void call_entry_point( void *func, HWND hwnd, HINSTANCE inst, void *cmdline, int show );
__ASM_GLOBAL_FUNC( call_entry_point,
                   "pushl %ebp\n\t"
                   __ASM_CFI(".cfi_adjust_cfa_offset 4\n\t")
                   __ASM_CFI(".cfi_rel_offset %ebp,0\n\t")
                   "movl %esp,%ebp\n\t"
                   __ASM_CFI(".cfi_def_cfa_register %ebp\n\t")
                   "pushl %edi\n\t"
                   __ASM_CFI(".cfi_rel_offset %edi,-4\n\t")
                   "pushl %esi\n\t"
                   __ASM_CFI(".cfi_rel_offset %esi,-8\n\t")
                   "pushl %ebx\n\t"
                   __ASM_CFI(".cfi_rel_offset %ebx,-12\n\t")
                   "subl $12,%esp\n\t"
                   "pushl 24(%ebp)\n\t"
                   "pushl 20(%ebp)\n\t"
                   "pushl 16(%ebp)\n\t"
                   "pushl 12(%ebp)\n\t"
                   "call *8(%ebp)\n\t"
                   "leal -12(%ebp),%esp\n\t"
                   "popl %ebx\n\t"
                   __ASM_CFI(".cfi_same_value %ebx\n\t")
                   "popl %esi\n\t"
                   __ASM_CFI(".cfi_same_value %esi\n\t")
                   "popl %edi\n\t"
                   __ASM_CFI(".cfi_same_value %edi\n\t")
                   "leave\n\t"
                   __ASM_CFI(".cfi_def_cfa %esp,4\n\t")
                   __ASM_CFI(".cfi_same_value %ebp\n\t")
                   "ret" )
#else
static void call_entry_point( void *func, HWND hwnd, HINSTANCE inst, void *cmdline, int show )
{
    void (WINAPI *entry_point)( HWND hwnd, HINSTANCE inst, void *cmdline, int show ) = func;
    entry_point( hwnd, inst, cmdline, show );
}
#endif

static void (WINAPI *pRunDLL_CallEntry16)( FARPROC proc, HWND hwnd, HINSTANCE inst,
                                           LPCSTR cmdline, INT cmdshow );

/*
 * Control_RunDLL needs to have a window. So lets make us a very simple window class.
 */
static ATOM register_class(void)
{
    WNDCLASSEXW wcex;

    wcex.cbSize = sizeof(WNDCLASSEXW);

    wcex.style          = CS_HREDRAW | CS_VREDRAW;
    wcex.lpfnWndProc    = DefWindowProcW;
    wcex.cbClsExtra     = 0;
    wcex.cbWndExtra     = 0;
    wcex.hInstance      = NULL;
    wcex.hIcon          = NULL;
    wcex.hCursor        = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wcex.hbrBackground  = (HBRUSH)(COLOR_WINDOW+1);
    wcex.lpszMenuName   = NULL;
    wcex.lpszClassName  = L"class_rundll32";
    wcex.hIconSm        = NULL;

    return RegisterClassExW(&wcex);
}

#ifdef __i386__

static HINSTANCE16 load_dll16( LPCWSTR dll )
{
    HINSTANCE16 (WINAPI *pLoadLibrary16)(LPCSTR libname);
    HINSTANCE16 ret = 0;
    DWORD len = WideCharToMultiByte( CP_ACP, 0, dll, -1, NULL, 0, NULL, NULL );
    char *dllA = malloc( len );

    if (dllA)
    {
        WideCharToMultiByte( CP_ACP, 0, dll, -1, dllA, len, NULL, NULL );
        pLoadLibrary16 = (void *)GetProcAddress( GetModuleHandleW(L"kernel32.dll"), (LPCSTR)35 );
        if (pLoadLibrary16) ret = pLoadLibrary16( dllA );
        free( dllA );
    }
    return ret;
}

static FARPROC16 get_entry_point16( HINSTANCE16 inst, LPCWSTR entry )
{
    FARPROC16 (WINAPI *pGetProcAddress16)(HMODULE16 hModule, LPCSTR name);
    FARPROC16 ret = 0;
    DWORD len = WideCharToMultiByte( CP_ACP, 0, entry, -1, NULL, 0, NULL, NULL );
    char *entryA = malloc( len );

    if (entryA)
    {
        WideCharToMultiByte( CP_ACP, 0, entry, -1, entryA, len, NULL, NULL );
        pGetProcAddress16 = (void *)GetProcAddress( GetModuleHandleW(L"kernel32.dll"), (LPCSTR)37 );
        if (pGetProcAddress16) ret = pGetProcAddress16( inst, entryA );
        free( entryA );
    }
    return ret;
}
#endif

static void *get_entry_point32( HMODULE module, LPCWSTR entry, BOOL *unicode )
{
    void *ret;

    /* determine if the entry point is an ordinal */
    if (entry[0] == '#')
    {
        INT_PTR ordinal = wcstol( entry + 1, NULL, 10 );
        if (ordinal <= 0)
            return NULL;

        *unicode = TRUE;
        ret = GetProcAddress( module, (LPCSTR)ordinal );
    }
    else
    {
        DWORD len = WideCharToMultiByte( CP_ACP, 0, entry, -1, NULL, 0, NULL, NULL );
        char *entryA = malloc( len + 1 );

        if (!entryA)
            return NULL;

        WideCharToMultiByte( CP_ACP, 0, entry, -1, entryA, len, NULL, NULL );

        /* first try the W version */
        *unicode = TRUE;
        strcat( entryA, "W" );
        if (!(ret = GetProcAddress( module, entryA )))
        {
            /* now the A version */
            *unicode = FALSE;
            entryA[strlen(entryA)-1] = 'A';
            if (!(ret = GetProcAddress( module, entryA )))
            {
                /* now the version without suffix */
                entryA[strlen(entryA)-1] = 0;
                ret = GetProcAddress( module, entryA );
            }
        }
        free( entryA );
    }
    return ret;
}

static WCHAR *parse_arguments( WCHAR *cmdline, WCHAR **dll, WCHAR **entrypoint )
{
    WCHAR *p;

    if (cmdline[0] == '"')
        p = wcschr( ++cmdline, '"' );
    else
        p = wcspbrk( cmdline, L" ,\t" );

    if (!p) return NULL;
    *p++ = 0;
    *dll = cmdline;
    /* skip spaces and commas */
    p += wcsspn( p, L" ,\t" );
    if (!*p) return NULL;
    *entrypoint = p;
    /* find end of entry point string */
    p += wcscspn( p, L" \t" );
    if (*p) *p++ = 0;
    p += wcsspn( p, L" \t" );
    return p;
}

/* win4wine: waits for the process that does the work and answers messages: a
 * program that sent one to all windows (DDE: Windows 2000's ncpa.cpl opening its
 * folder) waited 30 seconds for this process's */
static void wait_for_process( HANDLE process )
{
    MSG msg;

    if (win4wine_external_shell())
    {
        while (MsgWaitForMultipleObjects( 1, &process, FALSE, INFINITE, QS_ALLINPUT ) == WAIT_OBJECT_0 + 1)
        {
            while (PeekMessageW( &msg, 0, 0, 0, PM_REMOVE ))
                if (msg.message != WM_QUIT) DispatchMessageW( &msg );
        }
    }
    WaitForSingleObject( process, INFINITE );
}

/* In the Windows 7 and ReactOS shells' sessions, an entry point of shell32.dll
 * that Wine's shell32 does not have (Options_RunDLL: the Control Panel's Folder
 * Options and Taskbar and Start Menu) runs in the copy of rundll32 that the
 * prefix keeps under a name that gets the shell's own DLLs, where rundll32.exe
 * keeps Wine's: C:\\w7\\w7-rundll32.exe (prefix/win7.py, Windows 7's 64-bit
 * DLLs) or C:\\ros\\ros-rundll32.exe (prefix/reactos.py, ReactOS's 32-bit
 * DLLs). In Windows 2000's every entry point of shell32.dll does, in
 * C:\\win2k\\win2k-rundll32.exe (prefix/win2k.py, Windows 2000's 32-bit DLLs):
 * its Control Panel applets run with its shell32, as XP's with XP's. */
static void reexec_shell_dlls( WCHAR *args, const WCHAR *dll )
{
    const WCHAR *name = wcsrchr( dll, '\\' ) ? wcsrchr( dll, '\\' ) + 1 : dll;
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    WCHAR self[MAX_PATH], *cmdline;
    const WCHAR *app;
    DWORD exit_code;
    SIZE_T len;

    switch (win4wine_shell())
    {
    case WIN4WINE_SHELL_WIN7: app = L"C:\\w7\\w7-rundll32.exe"; break;
    case WIN4WINE_SHELL_REACTOS: app = L"C:\\ros\\ros-rundll32.exe"; break;
    case WIN4WINE_SHELL_WIN2K: app = L"C:\\win2k\\win2k-rundll32.exe"; break;
    default: return;
    }
    if (wcsicmp( name, L"shell32.dll" ) && wcsicmp( name, L"shell32" )) return;
    if (GetFileAttributesW( app ) == INVALID_FILE_ATTRIBUTES) return;
    if (GetModuleFileNameW( NULL, self, MAX_PATH ) && !wcsicmp( self, app )) return;

    len = wcslen(app) + wcslen(args) + 4;
    cmdline = malloc( len * sizeof(WCHAR) );
    swprintf( cmdline, len, L"\"%s\" %s", app, args );
    TRACE( "restarting with the shell's DLLs: %s\n", debugstr_w(cmdline) );
    GetStartupInfoW( &si );
    if (!CreateProcessW( app, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi )) return;
    wait_for_process( pi.hProcess );
    GetExitCodeProcess( pi.hProcess, &exit_code );
    ExitProcess( exit_code );
}

/* Entry points that Wine's shell32 only has as stubs: "Open with", which the
 * shells run for a file that no program is registered for. */
static BOOL is_shell32_stub( const WCHAR *entry )
{
    return !wcsicmp( entry, L"OpenAs_RunDLL" ) || !wcsicmp( entry, L"OpenAs_RunDLLA" ) ||
           !wcsicmp( entry, L"OpenAs_RunDLLW" );
}

static void reexec_self( WCHAR *args, WORD machine )
{
    SYSTEM_SUPPORTED_PROCESSOR_ARCHITECTURES_INFORMATION machines[8];
    WCHAR app[MAX_PATH];
    WCHAR *cmdline;
    HANDLE process = 0;
    STARTUPINFOEXW si = {{ sizeof(si.StartupInfo) }};
    PROCESS_INFORMATION pi;
    SIZE_T len, size = 1024;
    struct _PROC_THREAD_ATTRIBUTE_LIST *list = malloc( size );
    void *cookie;
    ULONG i;

    NtQuerySystemInformationEx( SystemSupportedProcessorArchitectures, &process, sizeof(process),
                                machines, sizeof(machines), NULL );
    for (i = 0; machines[i].Machine; i++) if (machines[i].Machine == machine) break;
    if (!GetSystemWow64Directory2W( app, MAX_PATH, machines[i].WoW64Container ?
                                    machine : IMAGE_FILE_MACHINE_TARGET_HOST )) return;
    wcscat( app, L"\\rundll32.exe" );

    TRACE( "restarting as %s cmdline %s\n", debugstr_w(app), debugstr_w(args) );

    len = wcslen(app) + wcslen(args) + 2;
    cmdline = malloc( len * sizeof(WCHAR) );
    swprintf( cmdline, len, L"%s %s", app, args );

    InitializeProcThreadAttributeList( list, 1, 0, &size );
    UpdateProcThreadAttribute( list, 0, PROC_THREAD_ATTRIBUTE_MACHINE_TYPE, &machine, sizeof(machine), NULL, NULL );
    si.StartupInfo.cb = sizeof(si);
    si.lpAttributeList = list;

    Wow64DisableWow64FsRedirection(&cookie);
    if (CreateProcessW( app, cmdline, NULL, NULL, FALSE, EXTENDED_STARTUPINFO_PRESENT,
                        NULL, NULL, &si.StartupInfo, &pi ))
    {
        DWORD exit_code;
        wait_for_process( pi.hProcess );
        GetExitCodeProcess( pi.hProcess, &exit_code );
        ExitProcess( exit_code );
    }
    Wow64RevertWow64FsRedirection(cookie);
}

/* What a console tells its property sheet, Windows' console.dll, and gets back
 * (XP, 2000 and ReactOS: in a section whose handle is CPlApplet's window). */
#pragma pack(push,4)
struct console_state
{
    ULONG    size;
    COORD    buffer_size;
    COORD    window_size;
    POINT    window_pos;
    COORD    font_size;
    ULONG    font_family;
    ULONG    font_weight;
    WCHAR    face_name[LF_FACESIZE];
    ULONG    cursor_size;
    BOOL     full_screen;
    BOOL     quick_edit;
    BOOL     auto_position;
    BOOL     insert_mode;
    USHORT   screen_attr;
    USHORT   popup_attr;
    BOOL     history_no_dup;
    ULONG    history_size;
    ULONG    history_buffers;
    COLORREF color_table[16];
    ULONG    code_page;
    ULONG    window;
    WCHAR    title[1];
};
#pragma pack(pop)

/* The same for Windows 7's, which the console calls in its own process:
 * CONSOLE_STATE_INFO in winconp.h of Microsoft's published console sources. */
struct console_state_win7
{
    COORD    buffer_size;
    COORD    window_size;
    int      window_x;
    int      window_y;
    COORD    font_size;
    UINT     font_family;
    UINT     font_weight;
    WCHAR    face_name[LF_FACESIZE];
    UINT     cursor_size;
    UINT     full_screen : 1;
    UINT     quick_edit : 1;
    UINT     auto_position : 1;
    UINT     insert_mode : 1;
    UINT     history_no_dup : 1;
    UINT     full_screen_supported : 1;
    UINT     update_values : 1;
    UINT     defaults : 1;
    WORD     screen_attr;
    WORD     popup_attr;
    UINT     history_size;
    UINT     history_buffers;
    COLORREF color_table[16];
    HWND     window;
    HICON    icon;
    WCHAR   *title;
    WCHAR   *link_title;
    UINT     code_page;
    UINT     reserved[32];
};

#define WM_CONSOLE_PROPERTIES_UPDATE (WM_USER + 201)
#define WM_CONSOLE_PROPERTIES_END    (WM_USER + 202)

static void console_properties_win7( APPLET_PROC applet, HWND window, HANDLE section )
{
    struct console_state_win7 info = { .window = window, .defaults = !section };
    struct console_state *state = NULL;
    STARTUPINFOW si;

    if (section)
    {
        GetStartupInfoW( &si );
        if (si.dwFlags & STARTF_TITLEISLINKNAME) info.link_title = si.lpTitle;
        if (!(state = MapViewOfFile( section, FILE_MAP_ALL_ACCESS, 0, 0, 0 ))) return;
        info.buffer_size     = state->buffer_size;
        info.window_size     = state->window_size;
        info.window_x        = state->window_pos.x;
        info.window_y        = state->window_pos.y;
        info.font_size       = state->font_size;
        info.font_family     = state->font_family;
        info.font_weight     = state->font_weight;
        info.cursor_size     = state->cursor_size;
        info.quick_edit      = !!state->quick_edit;
        info.auto_position   = !!state->auto_position;
        info.insert_mode     = !!state->insert_mode;
        info.history_no_dup  = !!state->history_no_dup;
        info.screen_attr     = state->screen_attr;
        info.popup_attr      = state->popup_attr;
        info.history_size    = state->history_size;
        info.history_buffers = state->history_buffers;
        info.title           = wcsdup( state->title );
        info.code_page       = state->code_page;
        memcpy( info.face_name, state->face_name, sizeof(info.face_name) );
        memcpy( info.color_table, state->color_table, sizeof(info.color_table) );
    }
    info.icon = (HICON)SendMessageW( window, WM_GETICON, ICON_SMALL, 0 );

    applet( window, CPL_DBLCLK, (LPARAM)&info, 0 );

    if (!state || !info.update_values) return;
    state->buffer_size     = info.buffer_size;
    state->window_size     = info.window_size;
    state->window_pos.x    = info.window_x;
    state->window_pos.y    = info.window_y;
    state->font_size       = info.font_size;
    state->font_family     = info.font_family;
    state->font_weight     = info.font_weight;
    state->cursor_size     = info.cursor_size;
    state->quick_edit      = info.quick_edit;
    state->auto_position   = info.auto_position;
    state->insert_mode     = info.insert_mode;
    state->history_no_dup  = info.history_no_dup;
    state->screen_attr     = info.screen_attr;
    state->popup_attr      = info.popup_attr;
    state->history_size    = info.history_size;
    state->history_buffers = info.history_buffers;
    memcpy( state->face_name, info.face_name, sizeof(info.face_name) );
    memcpy( state->color_table, info.color_table, sizeof(info.color_table) );
    SendMessageW( window, WM_CONSOLE_PROPERTIES_UPDATE, (WPARAM)section, 0 );
}

/* The values that Windows' setup gives the console: its TrueType fonts by code
 * page (* for no bold face) and its languages. The property sheets stop without
 * them, and Wine does not have them; what is there already stays. */
static void set_default_values(void)
{
    static const WCHAR fontsW[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Console\\TrueTypeFont";
    static const WCHAR nlsW[] = L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Console\\Nls";
    static const struct { const WCHAR *key, *name, *value; } values[] =
    {
        { fontsW, L"0", L"Lucida Console" },
        { fontsW, L"932", L"*\xff2d\xff33 \x30b4\x30b7\x30c3\x30af" }, /* MS Gothic */
        { fontsW, L"936", L"*\x65b0\x5b8b\x4f53" },                    /* NSimSun */
        { fontsW, L"949", L"*\xad74\xb9bc\xccb4" },                    /* GulimChe */
        { fontsW, L"950", L"*\x7d30\x660e\x9ad4" },                    /* MingLiU */
        { nlsW, L"00000404", L"" }, { nlsW, L"00000409", L"" }, { nlsW, L"00000411", L"" },
        { nlsW, L"00000412", L"" }, { nlsW, L"00000804", L"" },
    };
    unsigned int i;
    HKEY key;

    for (i = 0; i < ARRAY_SIZE(values); i++)
    {
        if (RegCreateKeyExW( HKEY_LOCAL_MACHINE, values[i].key, 0, NULL, 0,
                             KEY_READ | KEY_WRITE, NULL, &key, NULL )) continue;
        if (RegQueryValueExW( key, values[i].name, NULL, NULL, NULL, NULL ) == ERROR_FILE_NOT_FOUND)
            RegSetValueExW( key, values[i].name, 0, REG_SZ, (const BYTE *)values[i].value,
                            (wcslen( values[i].value ) + 1) * sizeof(WCHAR) );
        RegCloseKey( key );
    }
}

/* The console's raster fonts in all their sizes: Windows loads them at startup
 * ([386Enh] in system.ini), they are not in the registry's list of fonts. */
static void load_raster_fonts(void)
{
    static const WCHAR *names[] = { L"app932.fon", L"dosapp.fon", L"cga40woa.fon", L"cga80woa.fon",
                                    L"ega40woa.fon", L"ega80woa.fon" };
    BOOL japanese = GetOEMCP() == 932;
    WCHAR path[MAX_PATH + 24];
    unsigned int i, len = GetWindowsDirectoryW( path, MAX_PATH );

    for (i = japanese ? 0 : 1; i < (japanese ? 1 : ARRAY_SIZE(names)); i++)
    {
        swprintf( path + len, ARRAY_SIZE(path) - len, L"\\Fonts\\%s", names[i] );
        if (GetFileAttributesW( path ) != INVALID_FILE_ATTRIBUTES) AddFontResourceExW( path, FR_PRIVATE, NULL );
    }
}

/* rundll32 --console-properties WINDOW SECTION: a console's Properties, or its
 * Defaults with no section, with the shell's own console.dll (conhost starts it) */
static void console_properties( const WCHAR *args )
{
    HWND window;
    HANDLE section;
    WCHAR *end;
    HMODULE module;
    APPLET_PROC applet;

    window = LongToHandle( wcstoul( args, &end, 0 ));
    section = LongToHandle( wcstoul( end, NULL, 0 ));
    set_default_values();
    load_raster_fonts();

    if ((module = LoadLibraryW( L"console.dll" )) && (applet = (void *)GetProcAddress( module, "CPlApplet" )) &&
        applet( window, CPL_INIT, 0, 0 ))
    {
        if (win4wine_shell() == WIN4WINE_SHELL_WIN7) console_properties_win7( applet, window, section );
        else applet( section ? (HWND)section : window, CPL_DBLCLK, 0, 0 );
        applet( window, CPL_EXIT, 0, 0 );
    }
    else ERR( "no property sheet in console.dll, error %lu\n", GetLastError() );
    SendMessageW( window, WM_CONSOLE_PROPERTIES_END, 0, 0 );
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE hOldInstance, LPWSTR szCmdLine, int nCmdShow)
{
    HWND hWnd;
    LPWSTR szDllName, szEntryPoint, args;
    void *entry_point = NULL;
    BOOL unicode = FALSE, win16 = FALSE;
    HMODULE hDll, hCtx;
    WCHAR path[MAX_PATH];
    STARTUPINFOW info;
    ULONG_PTR cookie;
    ACTCTXW ctx;

    if (win4wine_external_shell() && !wcsncmp( szCmdLine, L"--console-properties ", 21 ))
    {
        console_properties( szCmdLine + 21 );
        return 0;
    }

    /* Initialize the rundll32 class */
    register_class();
    hWnd = CreateWindowW(L"class_rundll32", L"rundll32", WS_OVERLAPPEDWINDOW|WS_VISIBLE,
          CW_USEDEFAULT, 0, CW_USEDEFAULT, 0, NULL, NULL, NULL, NULL);

    /* Get the dll name and API EntryPoint */
    args = parse_arguments( wcsdup(szCmdLine), &szDllName, &szEntryPoint );
    if (!args) return 0;

    TRACE( "dll %s entry %s cmdline %s\n", wine_dbgstr_w(szDllName),
           wine_dbgstr_w(szEntryPoint), wine_dbgstr_w(args) );

    /* Activate context before DllMain() is called */
    if (SearchPathW(NULL, szDllName, NULL, ARRAY_SIZE(path), path, NULL))
    {
        memset(&ctx, 0, sizeof(ctx));
        ctx.cbSize = sizeof(ctx);
        ctx.lpSource = path;
        ctx.lpResourceName = MAKEINTRESOURCEW(123);
        ctx.dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID;
        hCtx = CreateActCtxW(&ctx);
        if (hCtx != INVALID_HANDLE_VALUE)
            ActivateActCtx(hCtx, &cookie);
        else
            WINE_TRACE("No manifest at ID 123 in %s\n", wine_dbgstr_w(path));
    }

    /* Load the library */
    hDll=LoadLibraryW(szDllName);
    if (hDll) entry_point = get_entry_point32( hDll, szEntryPoint, &unicode );
    else
    {
        HMODULE module;
        if (GetLastError() == ERROR_BAD_EXE_FORMAT &&
            (module = LoadLibraryExW( szDllName, 0, LOAD_LIBRARY_AS_IMAGE_RESOURCE )))
        {
            IMAGE_NT_HEADERS *nt = RtlImageNtHeader( (HMODULE)((ULONG_PTR)module & ~3) );
            reexec_self( szCmdLine, nt->FileHeader.Machine );
        }
#ifdef __i386__
        else
        {
            HINSTANCE16 dll = load_dll16( szDllName );
            if (dll <= 32)
            {
                /* Windows has a MessageBox here... */
                WINE_ERR("Unable to load %s\n",wine_dbgstr_w(szDllName));
                return 0;
            }
            win16 = TRUE;
            entry_point = get_entry_point16( dll, szEntryPoint );
        }
#endif
    }

    if ((!entry_point || win4wine_shell() == WIN4WINE_SHELL_WIN2K || is_shell32_stub( szEntryPoint )) && hDll)
        reexec_shell_dlls( szCmdLine, szDllName );

    if (!entry_point)
    {
        /* Windows has a MessageBox here... */
        WINE_ERR( "Unable to find the entry point %s in %s\n",
                  wine_dbgstr_w(szEntryPoint), wine_dbgstr_w(szDllName) );
        return 0;
    }

    GetStartupInfoW( &info );
    if (!(info.dwFlags & STARTF_USESHOWWINDOW)) info.wShowWindow = SW_SHOWDEFAULT;

    if (unicode)
    {
        WINE_TRACE( "Calling %s (%p,%p,%s,%d)\n", wine_dbgstr_w(szEntryPoint),
                    hWnd, instance, wine_dbgstr_w(args), info.wShowWindow );

        call_entry_point( entry_point, hWnd, instance, args, info.wShowWindow );
    }
    else
    {
        DWORD len = WideCharToMultiByte( CP_ACP, 0, args, -1, NULL, 0, NULL, NULL );
        char *cmdline = malloc( len );

        if (!cmdline)
            return 0;

        WideCharToMultiByte( CP_ACP, 0, args, -1, cmdline, len, NULL, NULL );

        WINE_TRACE( "Calling %s (%p,%p,%s,%d)\n", wine_dbgstr_w(szEntryPoint),
                    hWnd, instance, wine_dbgstr_a(cmdline), info.wShowWindow );

        if (win16)
        {
            HMODULE shell = LoadLibraryW( L"shell32.dll" );
            if (shell) pRunDLL_CallEntry16 = (void *)GetProcAddress( shell, (LPCSTR)122 );
            if (pRunDLL_CallEntry16)
                pRunDLL_CallEntry16( entry_point, hWnd, instance, cmdline, info.wShowWindow );
        }
        else call_entry_point( entry_point, hWnd, instance, cmdline, info.wShowWindow );
    }

    return 0; /* rundll32 always returns 0! */
}
