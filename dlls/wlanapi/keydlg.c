/*
 * The question for a wireless network's key (win4wine)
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
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "wine/debug.h"

#include "wlanapi.h"
#include "wireless.h"

WINE_DEFAULT_DEBUG_CHANNEL(wlanapi);

/* On Windows the WLAN service has the shell ask for the key of a network that
 * is new, in a way that is not documented. This asks with the dialog and the
 * words of Windows 7's own library for that, wlandlg.dll: the dialog has the
 * edit box and "Hide characters", and gets the instruction and the buttons.
 * Its code does not run here. */

#define IDD_KEY          301
#define IDC_KEY          401
#define IDC_HIDE         403
#define IDC_INSTRUCTION  1000  /* ours */
#define IDC_MESSAGE      1001

#define IDS_INCORRECT    240
#define IDS_ENTER_KEY    260
#define IDS_MISMATCH     261
#define IDS_ENTER_AGAIN  265   /* with the network's name */

#define IDS_CONNECTING   1001  /* WLanConn.dll's, with the network's name */

#define WM_CONNECTED     WM_APP       /* wparam: what connect() returned */
#define WM_DEACTIVATED   (WM_APP + 1)

/* in dialog units */
#define KEY_WIDTH   226
#define KEY_HEIGHT  116
#define PAGE_TOP    24         /* of what is in wlandlg's dialog */
#define BAR_TOP     92         /* of the grey part with the buttons */

struct key_dialog
{
    HMODULE module;
    const WCHAR *network;
    BOOL wep;
    WCHAR key[KEY_SIZE];
    int (*connect)( const WCHAR *key, void *arg );
    void *arg;
    HWND dialog;
    HANDLE thread;  /* connecting with the key */
    BOOL cancelled;
    BOOL activated; /* again, after the wizard */
    HFONT font;
    int bar;        /* BAR_TOP in pixels */
};

static HWND key_window; /* the one that asks */

/* "Connect to a network" in this process: the wizard's class has its CLSID */
static BOOL is_wizard( HWND hwnd )
{
    WCHAR class[128];
    DWORD pid;

    GetWindowThreadProcessId( hwnd, &pid );
    return pid == GetCurrentProcessId() && GetClassNameW( hwnd, class, ARRAY_SIZE(class) ) &&
           !wcsicmp( class, L"{5326DDDC-EC38-428D-B219-CE6DADB35DE3} NativeHWNDHost" );
}

static BOOL CALLBACK close_proc( HWND hwnd, LPARAM param )
{
    if (!is_wizard( hwnd )) return TRUE;
    PostMessageW( hwnd, WM_CLOSE, 0, 0 );
    return FALSE;
}

static BOOL is_hex( const WCHAR *key )
{
    return key[wcsspn( key, L"0123456789abcdefABCDEF" )] == 0;
}

/* what the standards allow: a passphrase or the key itself in hexadecimal */
static BOOL is_valid( const WCHAR *key, BOOL wep )
{
    unsigned int i, len = wcslen( key );

    for (i = 0; i < len; i++) if (key[i] < 32 || key[i] > 126) return FALSE;
    if (wep) return len == 5 || len == 13 || ((len == 10 || len == 26) && is_hex( key ));
    return (len >= 8 && len <= 63) || (len == 64 && is_hex( key ));
}

static HWND add_control( HWND dialog, const WCHAR *class, const WCHAR *text, DWORD style, int id,
                         int left, int top, int width, int height )
{
    RECT rect = { left, top, left + width, top + height };
    HWND hwnd;

    MapDialogRect( dialog, &rect );
    hwnd = CreateWindowExW( 0, class, text, WS_CHILD | WS_VISIBLE | style, rect.left, rect.top, rect.right - rect.left,
                            rect.bottom - rect.top, dialog, (HMENU)(LONG_PTR)id, GetModuleHandleW( NULL ), NULL );
    SendMessageW( hwnd, WM_SETFONT, SendMessageW( dialog, WM_GETFONT, 0, 0 ), FALSE );
    return hwnd;
}

/* a string with the network's name in the place of %1 */
static BOOL network_text( HMODULE module, UINT id, const WCHAR *network, WCHAR *text, DWORD size )
{
    DWORD_PTR args[] = { (DWORD_PTR)network };
    WCHAR format[256];

    text[0] = 0;
    return LoadStringW( module, id, format, ARRAY_SIZE(format) ) &&
           FormatMessageW( FORMAT_MESSAGE_FROM_STRING | FORMAT_MESSAGE_ARGUMENT_ARRAY, format, 0, 0, text, size,
                           (va_list *)args );
}

/* AGAIN: the last key was refused. */
static void ask( HWND dialog, struct key_dialog *data, BOOL again )
{
    WCHAR text[256];

    if (!again || !network_text( data->module, IDS_ENTER_AGAIN, data->network, text, ARRAY_SIZE(text) ))
        LoadStringW( data->module, IDS_ENTER_KEY, text, ARRAY_SIZE(text) );
    SetDlgItemTextW( dialog, IDC_INSTRUCTION, text );
    LoadStringW( data->module, again ? IDS_MISMATCH : IDS_ENTER_KEY, text, ARRAY_SIZE(text) );
    SetWindowTextW( dialog, text );
    SetDlgItemTextW( dialog, IDC_MESSAGE, L"" );
    SetDlgItemTextW( dialog, IDC_KEY, L"" );
    EnableWindow( GetDlgItem( dialog, IDC_KEY ), TRUE );
    EnableWindow( GetDlgItem( dialog, IDC_HIDE ), TRUE );
    EnableWindow( GetDlgItem( dialog, IDOK ), TRUE );
    SetForegroundWindow( dialog );
    SetFocus( GetDlgItem( dialog, IDC_KEY ) );
}

static DWORD CALLBACK connect_thread( void *arg )
{
    struct key_dialog *data = arg;
    int status = data->connect( data->key, data->arg );

    SecureZeroMemory( data->key, sizeof(data->key) );
    PostMessageW( data->dialog, WM_CONNECTED, status, 0 );
    return 0;
}

/* The key goes to the network while the window says so. */
static void start_connecting( HWND dialog, struct key_dialog *data )
{
    HMODULE module = LoadLibraryExW( L"WLanConn.dll", 0, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE );
    WCHAR text[256];

    network_text( module, IDS_CONNECTING, data->network, text, ARRAY_SIZE(text) );
    if (module) FreeLibrary( module );
    SetDlgItemTextW( dialog, IDC_MESSAGE, text );
    SetFocus( GetDlgItem( dialog, IDCANCEL ) );
    EnableWindow( GetDlgItem( dialog, IDC_KEY ), FALSE );
    EnableWindow( GetDlgItem( dialog, IDC_HIDE ), FALSE );
    EnableWindow( GetDlgItem( dialog, IDOK ), FALSE );
    if (!(data->thread = CreateThread( NULL, 0, connect_thread, data, 0, NULL ))) EndDialog( dialog, -1 );
}

static void init_dialog( HWND dialog, struct key_dialog *data )
{
    WCHAR text[256];
    RECT offset = { 0, PAGE_TOP, 0, BAR_TOP }, rect;
    LOGFONTW font;
    HWND child;

    MapDialogRect( dialog, &offset );
    data->bar = offset.bottom;
    for (child = GetWindow( dialog, GW_CHILD ); child; child = GetWindow( child, GW_HWNDNEXT ))
    {
        GetWindowRect( child, &rect );
        MapWindowPoints( 0, dialog, (POINT *)&rect, 2 );
        SetWindowPos( child, 0, rect.left, rect.top + offset.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE );
    }

    child = add_control( dialog, L"Static", L"", SS_NOPREFIX, IDC_INSTRUCTION, 5, 8, KEY_WIDTH - 10, 22 );
    if (GetObjectW( (HFONT)SendMessageW( dialog, WM_GETFONT, 0, 0 ), sizeof(font), &font ))
    {
        font.lfHeight = MulDiv( font.lfHeight, 4, 3 );
        if ((data->font = CreateFontIndirectW( &font ))) SendMessageW( child, WM_SETFONT, (WPARAM)data->font, FALSE );
    }
    add_control( dialog, L"Static", L"", SS_NOPREFIX, IDC_MESSAGE, 5, 68, KEY_WIDTH - 10, 20 );
    LoadStringW( GetModuleHandleW( L"wlanapi.dll" ), IDS_OK, text, ARRAY_SIZE(text) );
    add_control( dialog, L"Button", text, WS_TABSTOP | WS_GROUP | BS_DEFPUSHBUTTON, IDOK, KEY_WIDTH - 110, BAR_TOP + 5, 50, 14 );
    LoadStringW( GetModuleHandleW( L"wlanapi.dll" ), IDS_CANCEL, text, ARRAY_SIZE(text) );
    add_control( dialog, L"Button", text, WS_TABSTOP, IDCANCEL, KEY_WIDTH - 55, BAR_TOP + 5, 50, 14 );

    SendDlgItemMessageW( dialog, IDC_KEY, EM_SETLIMITTEXT, KEY_SIZE - 1, 0 );
    SendDlgItemMessageW( dialog, IDC_KEY, EM_SETPASSWORDCHAR, 0, 0 );
    data->dialog = key_window = dialog;
    ask( dialog, data, FALSE );
}

static INT_PTR CALLBACK key_proc( HWND dialog, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct key_dialog *data = (struct key_dialog *)GetWindowLongPtrW( dialog, DWLP_USER );
    WCHAR text[256];
    RECT rect;

    switch (msg)
    {
    case WM_INITDIALOG:
        SetWindowLongPtrW( dialog, DWLP_USER, lparam );
        init_dialog( dialog, (struct key_dialog *)lparam );
        return FALSE;
    case WM_ERASEBKGND:
        GetClientRect( dialog, &rect );
        rect.top = data->bar;
        FillRect( (HDC)wparam, &rect, GetSysColorBrush( COLOR_3DFACE ) );
        rect.bottom = rect.top;
        rect.top = 0;
        FillRect( (HDC)wparam, &rect, GetSysColorBrush( COLOR_WINDOW ) );
        SetWindowLongPtrW( dialog, DWLP_MSGRESULT, TRUE );
        return TRUE;
    case WM_CTLCOLORSTATIC:
        SetBkColor( (HDC)wparam, GetSysColor( COLOR_WINDOW ) );
        /* the colour of the Aero wizards' instructions */
        if ((HWND)lparam == GetDlgItem( dialog, IDC_INSTRUCTION )) SetTextColor( (HDC)wparam, RGB( 0, 51, 153 ) );
        return (INT_PTR)GetSysColorBrush( COLOR_WINDOW );
    case WM_COMMAND:
        switch (LOWORD(wparam))
        {
        case IDC_HIDE:
            SendDlgItemMessageW( dialog, IDC_KEY, EM_SETPASSWORDCHAR,
                                 IsDlgButtonChecked( dialog, IDC_HIDE ) ? 0x25cf : 0, 0 );
            InvalidateRect( GetDlgItem( dialog, IDC_KEY ), NULL, TRUE );
            break;
        case IDOK:
            GetDlgItemTextW( dialog, IDC_KEY, data->key, KEY_SIZE );
            if (is_valid( data->key, data->wep ))
            {
                start_connecting( dialog, data );
                break;
            }
            LoadStringW( data->module, IDS_INCORRECT, text, ARRAY_SIZE(text) );
            SetDlgItemTextW( dialog, IDC_MESSAGE, text );
            SendDlgItemMessageW( dialog, IDC_KEY, EM_SETSEL, 0, -1 );
            SetFocus( GetDlgItem( dialog, IDC_KEY ) );
            break;
        case IDCANCEL:
            data->cancelled = TRUE;
            if (data->thread) ShowWindow( dialog, SW_HIDE ); /* until it is known what became of it */
            else EndDialog( dialog, KEY_CANCELLED );
            break;
        }
        return TRUE;
    case WM_CONNECTED:
        CloseHandle( data->thread );
        data->thread = NULL;
        if ((int)wparam == KEY_REFUSED && !data->cancelled) ask( dialog, data, TRUE );
        else EndDialog( dialog, (int)wparam );
        return TRUE;
    case WM_ACTIVATE:
        if (LOWORD(wparam) == WA_INACTIVE) PostMessageW( dialog, WM_DEACTIVATED, 0, 0 );
        break;
    case WM_DEACTIVATED:
        /* The wizard may show its progress two seconds after the start, in
         * front. It hides again when it is not the active window. */
        if (data->activated || !is_wizard( GetForegroundWindow() )) return TRUE;
        data->activated = TRUE;
        SetForegroundWindow( dialog );
        return TRUE;
    case WM_DESTROY:
        key_window = 0;
        if (data && data->font) DeleteObject( data->font );
        break;
    }
    return FALSE;
}

/* Windows asks for the key in the wizard, and Cancel ends that. Here it waits,
 * hidden: close it as its own Cancel button would. FALSE: there is none. */
BOOL close_wizard(void)
{
    return !EnumWindows( close_proc, 0 );
}

/* Cancel was pressed in the wizard. */
BOOL cancel_key(void)
{
    HWND window = key_window;

    return window && PostMessageW( window, WM_COMMAND, IDCANCEL, 0 );
}

/* Ask for the key of NETWORK and connect() with it, again while the key is
 * refused; what connect() returned, or -1. The wizard's own window is hidden
 * meanwhile. */
int ask_key( const WCHAR *network, BOOL wep, int (*connect)( const WCHAR *key, void *arg ), void *arg,
             BOOL *cancelled )
{
#include "pshpack2.h"
    struct { WORD version, signature; DWORD help, exstyle, style; WORD count; short x, y, cx, cy; } *template = NULL;
#include "poppack.h"
    struct key_dialog data = { 0 };
    INT_PTR ret = -1;
    HRSRC resource;
    HWND owner;
    DWORD size;

    *cancelled = FALSE;
    data.module = LoadLibraryExW( L"wlandlg.dll", 0, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE );
    if (!data.module) return -1;
    data.network = network;
    data.wep = wep;
    data.connect = connect;
    data.arg = arg;
    if ((resource = FindResourceW( data.module, MAKEINTRESOURCEW( IDD_KEY ), (const WCHAR *)RT_DIALOG )) &&
        (size = SizeofResource( data.module, resource )) > sizeof(*template) && (template = malloc( size )))
    {
        memcpy( template, LockResource( LoadResource( data.module, resource ) ), size );
        if (template->signature == 0xffff)
        {
            template->style = (template->style & (DS_SETFONT | DS_FIXEDSYS)) | DS_MODALFRAME | DS_CENTER |
                              WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN | WS_VISIBLE;
            template->cx = KEY_WIDTH;
            template->cy = KEY_HEIGHT;
            /* a hidden owner, as the wizard has: no button in the taskbar */
            owner = CreateWindowW( L"Static", NULL, WS_POPUP, 0, 0, 0, 0, 0, 0, 0, NULL );
            ret = DialogBoxIndirectParamW( GetModuleHandleW( NULL ), (DLGTEMPLATE *)template, owner, key_proc,
                                           (LPARAM)&data );
            DestroyWindow( owner );
        }
        else WARN( "unknown dialog\n" );
        free( template );
    }
    else WARN( "no dialog in wlandlg.dll\n" );
    FreeLibrary( data.module );
    SecureZeroMemory( data.key, sizeof(data.key) );
    *cancelled = data.cancelled;
    return ret;
}
