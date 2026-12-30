/*
 * Windows Help
 *
 * Copyright 1996 Martin von Loewis
 *           2002 Eric Pouech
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

#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winnls.h"
#include "wine/debug.h"
#include "resources.h"
#include "user_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(win);

/* Wine doesn't use the way WinHelp API sends information in Windows, because:
 * 1/ it's not consistent across Win9x, NT...
 * 2/ NT implementation is not yet fully understood (and includes some shared
 *     memory mechanism)
 * 3/ uses a dynamically allocated message number (WM_WINHELP), which 
 *    obfuscates the code
 *
 * So we use (for now) the simple protocol:
 * 1/ it's based on copy data
 * 2/ we tag the message with a magic number, to make it a bit more robust 
 *   (even if it's not 100% safe)
 * 3/ data structure (WINHELP) has the same layout that the one used on Win95. 
 *    This doesn't bring much, except not going to far away from real 
 *    implementation.
 *
 * This means anyway that native winhelp.exe and winhlp32.exe cannot be 
 * called/manipulated from WinHelp API.
 */
typedef struct
{
    WORD size;
    WORD command;
    LONG data;
    LONG reserved;
    WORD ofsFilename;
    WORD ofsData;
} WINHELP;

/* magic number for this message:
 *  aide means help is French ;-) 
 *  SOS means ???
 */
#define WINHELP_MAGIC   0xA1DE505

#define HELP_NO_CONTROL ~0u

/* The topic of a control in the array of HELP_WM_HELP and HELP_CONTEXTMENU:
 * pairs of a control identifier and a topic, ended by a zero identifier. */
static BOOL get_control_topic( HWND hwnd, const DWORD *ids, DWORD *topic )
{
    DWORD id = GetDlgCtrlID( hwnd );

    for (; ids && ids[0]; ids += 2)
    {
        if (ids[0] != id) continue;
        *topic = ids[1];
        return TRUE;
    }
    return FALSE;
}

/* Find the control to show help for, and its topic: HELP_NO_CONTROL for none.
 * The edit field and the list of a combo box stand for the combo box. What
 * the array does not have gets a topic of windows.hlp, as on Windows XP. */
static HWND find_help_control( HWND hwnd, const DWORD *ids, DWORD *topic, const char **file )
{
    WCHAR class[16];
    HWND parent;

    if (get_control_topic( hwnd, ids, topic )) return hwnd;
    if ((GetWindowLongW( hwnd, GWL_STYLE ) & WS_CHILD) && (parent = GetParent( hwnd )) &&
        RealGetWindowClassW( parent, class, ARRAY_SIZE(class) ) && !wcsicmp( class, L"ComboBox" ) &&
        get_control_topic( parent, ids, topic ))
        return parent;

    *file = NULL;
    switch (GetDlgCtrlID( hwnd ))
    {
    case IDOK:     *topic = IDH_OK; break;
    case IDCANCEL: *topic = IDH_CANCEL; break;
    case IDHELP:   *topic = IDH_HELP; break;
    case 0:
    case 0xffff:
    case -1:       *topic = HELP_NO_CONTROL; break;
    default:       *topic = IDH_MISSING_CONTEXT; break;
    }
    return hwnd;
}

/* The menu of HELP_CONTEXTMENU, with "What's This?" alone. */
static BOOL track_help_menu( HWND hwnd, POINT pos )
{
    WCHAR text[64];
    HMENU menu;
    BOOL ret;

    if (!LoadStringW( user32_module, IDS_WHATS_THIS, text, ARRAY_SIZE(text) )) return FALSE;
    if (!(menu = NtUserCreatePopupMenu())) return FALSE;
    AppendMenuW( menu, MF_STRING, 1, text );
    ret = TrackPopupMenu( menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pos.x, pos.y, 0, hwnd, NULL );
    NtUserDestroyMenu( menu );
    return ret;
}

/* HELP_WM_HELP and HELP_CONTEXTMENU: show the topic of a control in a pop-up
 * at the control. One with the topic -1 shows nothing. */
static BOOL show_control_help( HWND hwnd, const char *file, UINT command, const DWORD *ids )
{
    DWORD pos = NtUserGetMessagePos();
    POINT pt = { (short)LOWORD(pos), (short)HIWORD(pos) };
    HWND control = hwnd;
    DWORD topic;
    RECT rect;

    if (command == HELP_CONTEXTMENU && !(GetWindowLongW( hwnd, GWL_STYLE ) & WS_CHILD))
    {
        /* a disabled control and a static one leave the click to the dialog */
        POINT client = pt;

        ScreenToClient( hwnd, &client );
        control = ChildWindowFromPointEx( hwnd, client, CWP_SKIPINVISIBLE );
        if (!control || control == hwnd) return TRUE;
    }
    control = find_help_control( control, ids, &topic, &file );
    if (topic == HELP_NO_CONTROL)
    {
        TRACE( "no topic for %p\n", control );
        return TRUE;
    }

    GetWindowRect( control, &rect );
    if (command == HELP_CONTEXTMENU)
    {
        /* from the keyboard, the pointer can be anywhere */
        if (!PtInRect( &rect, pt ))
        {
            pt.x = (rect.left + rect.right) / 2;
            pt.y = (rect.top + rect.bottom) / 2;
        }
        if (!track_help_menu( hwnd, pt )) return TRUE;
    }

    if (!file) file = "windows.hlp";
    if (!WinHelpA( hwnd, file, HELP_SETPOPUP_POS, MAKELONG( (rect.left + rect.right) / 2,
                                                            (rect.top + rect.bottom) / 2 ) ))
        return FALSE;
    return WinHelpA( hwnd, file, HELP_CONTEXTPOPUP, topic );
}

/**********************************************************************
 *		WinHelpA (USER32.@)
 */
BOOL WINAPI WinHelpA( HWND hWnd, LPCSTR lpHelpFile, UINT wCommand, ULONG_PTR dwData )
{
    COPYDATASTRUCT      cds;
    HWND                hDest;
    int                 size, dsize, nlen;
    WINHELP*            lpwh;
    LRESULT             ret;

    if (wCommand == HELP_WM_HELP || wCommand == HELP_CONTEXTMENU)
        return show_control_help( hWnd, lpHelpFile, wCommand, (const DWORD *)dwData );

    hDest = FindWindowA("MS_WINHELP", NULL);
    if (!hDest) 
    {
        if (wCommand == HELP_QUIT) return TRUE;
        if (WinExec("winhlp32.exe -x", SW_SHOWNORMAL) < 32) 
        {
            ERR("can't start winhlp32.exe -x ?\n");
            return FALSE;
        }
        if (!(hDest = FindWindowA("MS_WINHELP", NULL))) 
        {
            FIXME("Did not find a MS_WINHELP Window\n");
            return FALSE;
        }
    }

    switch (wCommand)
    {
    case HELP_CONTEXT:
    case HELP_SETCONTENTS:
    case HELP_CONTENTS:
    case HELP_CONTEXTPOPUP:
    case HELP_SETPOPUP_POS:
    case HELP_FORCEFILE:
    case HELP_HELPONHELP:
    case HELP_FINDER:
    case HELP_QUIT:
        dsize = 0;
        break;
    case HELP_KEY:
    case HELP_PARTIALKEY:
    case HELP_COMMAND:
        dsize = dwData ? strlen((LPSTR)dwData) + 1 : 0;
        break;
    case HELP_MULTIKEY:
        dsize = ((LPMULTIKEYHELPA)dwData)->mkSize;
        break;
    case HELP_SETWINPOS:
        dsize = ((LPHELPWININFOA)dwData)->wStructSize;
        break;
    default:
        FIXME("Unknown help command %d\n", wCommand);
        return FALSE;
    }
    if (lpHelpFile)
        nlen = strlen(lpHelpFile) + 1;
    else
        nlen = 0;
    size = sizeof(WINHELP) + nlen + dsize;

    lpwh = HeapAlloc(GetProcessHeap(), 0, size);
    if (!lpwh) return FALSE;

    cds.dwData = WINHELP_MAGIC;
    cds.cbData = size;
    cds.lpData = (void*)lpwh;

    lpwh->size = size;
    lpwh->command = wCommand;
    lpwh->data = dwData;
    if (nlen) 
    {
        strcpy(((char*)lpwh) + sizeof(WINHELP), lpHelpFile);
        lpwh->ofsFilename = sizeof(WINHELP);
    } else
        lpwh->ofsFilename = 0;
    if (dsize) 
    {
        memcpy(((char*)lpwh) + sizeof(WINHELP) + nlen, (LPSTR)dwData, dsize);
        lpwh->ofsData = sizeof(WINHELP) + nlen;
    } else
        lpwh->ofsData = 0;
    TRACE("Sending[%u]: cmd=%u data=%08lx fn=%s\n",
          lpwh->size, lpwh->command, lpwh->data,
          lpwh->ofsFilename ? (LPSTR)lpwh + lpwh->ofsFilename : "");

    /* the help window becomes the active one */
    AllowSetForegroundWindow( ASFW_ANY );
    ret = SendMessageA(hDest, WM_COPYDATA, (WPARAM)hWnd, (LPARAM)&cds);
    HeapFree(GetProcessHeap(), 0, lpwh);
    return ret;
}


/**********************************************************************
 *		WinHelpW (USER32.@)
 */
BOOL WINAPI WinHelpW( HWND hWnd, LPCWSTR helpFile, UINT command, ULONG_PTR dwData )
{
    INT len;
    LPSTR file;
    BOOL ret = FALSE;

    if (!helpFile) return WinHelpA( hWnd, NULL, command, dwData );

    len = WideCharToMultiByte( CP_ACP, 0, helpFile, -1, NULL, 0, NULL, NULL );
    if ((file = HeapAlloc( GetProcessHeap(), 0, len )))
    {
        WideCharToMultiByte( CP_ACP, 0, helpFile, -1, file, len, NULL, NULL );
        ret = WinHelpA( hWnd, file, command, dwData );
        HeapFree( GetProcessHeap(), 0, file );
    }
    return ret;
}
