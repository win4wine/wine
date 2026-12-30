/* Control Panel management
 *
 * Copyright 2001 Eric Pouech
 * Copyright 2008 Owen Rudge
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

#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "winreg.h"
#include "wine/debug.h"
#include "cpl.h"
#include "commctrl.h"

#define NO_SHLWAPI_REG
#include "shlwapi.h"

#include "cpanel.h"
#include "shresdef.h"
#include "shell32_main.h"
#include "wine/win4wine.h"

#define MAX_STRING_LEN      1024

WINE_DEFAULT_DEBUG_CHANNEL(shlctrl);

void Control_UnloadApplet(CPlApplet* applet)
{
    unsigned	i;

    for (i = 0; i < applet->count; i++)
        applet->proc(applet->hWnd, CPL_STOP, i, applet->info[i].data);

    if (applet->proc) applet->proc(applet->hWnd, CPL_EXIT, 0L, 0L);
    FreeLibrary(applet->hModule);
    if (applet->context_activated)
        DeactivateActCtx(0, applet->cookie);
    ReleaseActCtx(applet->context);
    list_remove( &applet->entry );
    free(applet->cmd);
    free(applet);
}

CPlApplet*	Control_LoadApplet(HWND hWnd, LPCWSTR cmd, CPanel* panel)
{
    WCHAR path[MAX_PATH];
    CPlApplet*	applet;
    DWORD len;
    unsigned 	i;
    CPLINFO	info;
    NEWCPLINFOW newinfo;
    ACTCTXW ctx;

    if (!(applet = calloc(1, sizeof(*applet))))
       return applet;

    applet->context = INVALID_HANDLE_VALUE;

    len = ExpandEnvironmentStringsW(cmd, NULL, 0);
    if (len > 0)
    {
        if (!(applet->cmd = malloc((len + 1) * sizeof(WCHAR))))
        {
            WARN("Cannot allocate memory for applet path\n");
            goto theError;
        }
        ExpandEnvironmentStringsW(cmd, applet->cmd, len+1);
    }
    else
    {
        WARN("Cannot expand applet path\n");
        goto theError;
    }

    applet->hWnd = hWnd;

    /* Activate context before DllMain() is called */
    if (SearchPathW(NULL, applet->cmd, NULL, ARRAY_SIZE(path), path, NULL))
    {
        memset(&ctx, 0, sizeof(ctx));
        ctx.cbSize = sizeof(ctx);
        ctx.lpSource = path;
        ctx.lpResourceName = MAKEINTRESOURCEW(123);
        ctx.dwFlags = ACTCTX_FLAG_RESOURCE_NAME_VALID;
        applet->context = CreateActCtxW(&ctx);
        if (applet->context != INVALID_HANDLE_VALUE)
            applet->context_activated = ActivateActCtx(applet->context, &applet->cookie);
        else
            TRACE("No manifest at ID 123 in %s\n", wine_dbgstr_w(path));
    }

    if (!(applet->hModule = LoadLibraryW(applet->cmd))) {
        WARN("Cannot load control panel applet %s\n", debugstr_w(applet->cmd));
	goto theError;
    }
    if (!(applet->proc = (APPLET_PROC)GetProcAddress(applet->hModule, "CPlApplet"))) {
        WARN("Not a valid control panel applet %s\n", debugstr_w(applet->cmd));
	goto theError;
    }
    if (!applet->proc(hWnd, CPL_INIT, 0L, 0L)) {
        WARN("Init of applet has failed\n");
	goto theError;
    }
    if ((applet->count = applet->proc(hWnd, CPL_GETCOUNT, 0L, 0L)) == 0) {
        WARN("No subprogram in applet\n");
        applet->proc(applet->hWnd, CPL_EXIT, 0, 0);
	goto theError;
    }

    applet = _recalloc(applet, 1, FIELD_OFFSET(CPlApplet, info[applet->count]));

    for (i = 0; i < applet->count; i++) {
       ZeroMemory(&newinfo, sizeof(newinfo));
       newinfo.dwSize = sizeof(NEWCPLINFOA);
       applet->info[i].helpfile[0] = 0;
       /* proc is supposed to return a null value upon success for
	* CPL_INQUIRE and CPL_NEWINQUIRE
	* However, real drivers don't seem to behave like this
	* So, use introspection rather than return value
	*/
       applet->proc(hWnd, CPL_INQUIRE, i, (LPARAM)&info);
       applet->info[i].data = info.lData;
       if (info.idIcon != CPL_DYNAMIC_RES)
	   applet->info[i].icon = LoadIconW(applet->hModule, MAKEINTRESOURCEW(info.idIcon));
       if (info.idName != CPL_DYNAMIC_RES)
	   LoadStringW(applet->hModule, info.idName,
		       applet->info[i].name, ARRAY_SIZE(applet->info[i].name));
       if (info.idInfo != CPL_DYNAMIC_RES)
	   LoadStringW(applet->hModule, info.idInfo,
		       applet->info[i].info, ARRAY_SIZE(applet->info[i].info));

       /* some broken control panels seem to return incorrect values in CPL_INQUIRE,
          but proper data in CPL_NEWINQUIRE. if we get an empty string or a null
          icon, see what we can get from CPL_NEWINQUIRE */

       if (!applet->info[i].name[0]) info.idName = CPL_DYNAMIC_RES;

       /* zero-length szInfo may not be a buggy applet, but it doesn't hurt for us
          to check anyway */

       if (!applet->info[i].info[0]) info.idInfo = CPL_DYNAMIC_RES;

       if (applet->info[i].icon == NULL)
           info.idIcon = CPL_DYNAMIC_RES;

       if ((info.idIcon == CPL_DYNAMIC_RES) || (info.idName == CPL_DYNAMIC_RES) ||
           (info.idInfo == CPL_DYNAMIC_RES)) {
	   applet->proc(hWnd, CPL_NEWINQUIRE, i, (LPARAM)&newinfo);

	   applet->info[i].data = newinfo.lData;
	   if (info.idIcon == CPL_DYNAMIC_RES) {
	       if (!newinfo.hIcon) WARN("couldn't get icon for applet %u\n", i);
	       applet->info[i].icon = newinfo.hIcon;
	   }
	   if (newinfo.dwSize == sizeof(NEWCPLINFOW)) {
	       if (info.idName == CPL_DYNAMIC_RES)
	           memcpy(applet->info[i].name, newinfo.szName, sizeof(newinfo.szName));
	       if (info.idInfo == CPL_DYNAMIC_RES)
	           memcpy(applet->info[i].info, newinfo.szInfo, sizeof(newinfo.szInfo));
	       memcpy(applet->info[i].helpfile, newinfo.szHelpFile, sizeof(newinfo.szHelpFile));
	   } else {
               NEWCPLINFOA *infoA = (NEWCPLINFOA *)&newinfo;

	       if (info.idName == CPL_DYNAMIC_RES)
                   MultiByteToWideChar(CP_ACP, 0, infoA->szName, ARRAY_SIZE(infoA->szName),
                       applet->info[i].name, ARRAY_SIZE(applet->info[i].name));
	       if (info.idInfo == CPL_DYNAMIC_RES)
                   MultiByteToWideChar(CP_ACP, 0, infoA->szInfo, ARRAY_SIZE(infoA->szInfo),
                       applet->info[i].info, ARRAY_SIZE(applet->info[i].info));
               MultiByteToWideChar(CP_ACP, 0, infoA->szHelpFile, ARRAY_SIZE(infoA->szHelpFile),
                       applet->info[i].helpfile, ARRAY_SIZE(applet->info[i].helpfile));
           }
       }
    }

    list_add_head( &panel->applets, &applet->entry );
    return applet;

 theError:
    FreeLibrary(applet->hModule);
    if (applet->context_activated)
        DeactivateActCtx(0, applet->cookie);
    ReleaseActCtx(applet->context);
    free(applet->cmd);
    free(applet);
    return NULL;
}

#define IDC_LISTVIEW        1000
#define IDC_STATUSBAR       1001

#define NUM_COLUMNS            2
#define LISTVIEW_DEFSTYLE   (WS_CHILD | WS_VISIBLE | WS_TABSTOP |\
                             LVS_SORTASCENDING | LVS_AUTOARRANGE | LVS_SINGLESEL)

static BOOL Control_CreateListView (CPanel *panel)
{
    static const WCHAR empty_string[] = {0};
    RECT ws, sb;
    WCHAR buf[MAX_STRING_LEN];
    LVCOLUMNW lvc;

    /* Create list view */
    GetClientRect(panel->hWndStatusBar, &sb);
    GetClientRect(panel->hWnd, &ws);

    panel->hWndListView = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW,
                          empty_string, LISTVIEW_DEFSTYLE | LVS_ICON,
                          0, 0, ws.right - ws.left, ws.bottom - ws.top -
                          (sb.bottom - sb.top), panel->hWnd,
                          (HMENU) IDC_LISTVIEW, panel->hInst, NULL);

    if (!panel->hWndListView)
        return FALSE;

    /* Create image lists for list view */
    panel->hImageListSmall = ImageList_Create(GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON), ILC_COLOR32 | ILC_MASK, 1, 1);
    panel->hImageListLarge = ImageList_Create(GetSystemMetrics(SM_CXICON),
        GetSystemMetrics(SM_CYICON), ILC_COLOR32 | ILC_MASK, 1, 1);

    SendMessageW(panel->hWndListView, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)panel->hImageListSmall);
    SendMessageW(panel->hWndListView, LVM_SETIMAGELIST, LVSIL_NORMAL, (LPARAM)panel->hImageListLarge);

    /* Create columns for list view */
    lvc.mask = LVCF_FMT | LVCF_TEXT | LVCF_SUBITEM | LVCF_WIDTH;
    lvc.pszText = buf;
    lvc.fmt = LVCFMT_LEFT;

    /* Name column */
    lvc.iSubItem = 0;
    lvc.cx = (ws.right - ws.left) / 3;
    LoadStringW(shell32_hInstance, IDS_CPANEL_NAME, buf, ARRAY_SIZE(buf));

    if (ListView_InsertColumnW(panel->hWndListView, 0, &lvc) == -1)
        return FALSE;

    /* Description column */
    lvc.iSubItem = 1;
    lvc.cx = ((ws.right - ws.left) / 3) * 2;
    LoadStringW(shell32_hInstance, IDS_CPANEL_DESCRIPTION, buf, ARRAY_SIZE(buf));

    if (ListView_InsertColumnW(panel->hWndListView, 1, &lvc) == -1)
        return FALSE;

    return(TRUE);
}

static void 	 Control_WndProc_Create(HWND hWnd, const CREATESTRUCTW* cs)
{
   CPanel* panel = cs->lpCreateParams;
   HMENU hMenu, hSubMenu;
   CPlApplet* applet;
   MENUITEMINFOW mii;
   unsigned int i;
   int menucount, index;
   CPlItem *item;
   LVITEMW lvItem;
   INITCOMMONCONTROLSEX icex;
   INT sb_parts;
   int itemidx;

   SetWindowLongPtrW(hWnd, 0, (LONG_PTR)panel);
   panel->hWnd = hWnd;

   /* Initialise common control DLL */
   icex.dwSize = sizeof(INITCOMMONCONTROLSEX);
   icex.dwICC = ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES;
   InitCommonControlsEx(&icex);

   /* create the status bar */
   if (!(panel->hWndStatusBar = CreateStatusWindowW(WS_CHILD | WS_VISIBLE | CCS_BOTTOM | SBARS_SIZEGRIP, NULL, hWnd, IDC_STATUSBAR)))
       return;

   sb_parts = -1;
   SendMessageW(panel->hWndStatusBar, SB_SETPARTS, 1, (LPARAM) &sb_parts);

   /* create the list view */
   if (!Control_CreateListView(panel))
       return;

   hMenu = LoadMenuW(shell32_hInstance, MAKEINTRESOURCEW(MENU_CPANEL));

   /* insert menu items for applets */
   hSubMenu = GetSubMenu(hMenu, 0);
   menucount = 0;

   LIST_FOR_EACH_ENTRY( applet, &panel->applets, CPlApplet, entry )
   {
      for (i = 0; i < applet->count; i++) {
         /* set up a CPlItem for this particular subprogram */
         item = malloc(sizeof(CPlItem));

         if (!item)
            continue;

         item->applet = applet;
         item->id = i;

         mii.cbSize = sizeof(MENUITEMINFOW);
         mii.fMask = MIIM_ID | MIIM_STRING | MIIM_DATA;
         mii.dwTypeData = applet->info[i].name;
         mii.cch = ARRAY_SIZE(applet->info[i].name);
         mii.wID = IDM_CPANEL_APPLET_BASE + menucount;
         mii.dwItemData = (ULONG_PTR)item;

         if (InsertMenuItemW(hSubMenu, menucount, TRUE, &mii)) {
            /* add the list view item */
            HICON icon = applet->info[i].icon;
            if (!icon) icon = LoadImageW( 0, (LPCWSTR)IDI_WINLOGO, IMAGE_ICON, 0, 0, LR_SHARED );
            index = ImageList_AddIcon(panel->hImageListLarge, icon);
            ImageList_AddIcon(panel->hImageListSmall, icon);

            lvItem.mask = LVIF_IMAGE | LVIF_TEXT | LVIF_PARAM;
            lvItem.iItem = menucount;
            lvItem.iSubItem = 0;
            lvItem.pszText = applet->info[i].name;
            lvItem.iImage = index;
            lvItem.lParam = (LPARAM) item;

            itemidx = ListView_InsertItemW(panel->hWndListView, &lvItem);

            /* add the description */
            ListView_SetItemTextW(panel->hWndListView, itemidx, 1, applet->info[i].info);

            /* update menu bar, increment count */
            DrawMenuBar(hWnd);
            menucount++;
         }
      }
   }

   panel->total_subprogs = menucount;

   /* check the "large items" icon in the View menu */
   hSubMenu = GetSubMenu(hMenu, 1);
   CheckMenuRadioItem(hSubMenu, FCIDM_SHVIEW_BIGICON, FCIDM_SHVIEW_REPORTVIEW,
      FCIDM_SHVIEW_BIGICON, MF_BYCOMMAND);

   SetMenu(hWnd, hMenu);
}

static void Control_FreeCPlItems(HWND hWnd, CPanel *panel)
{
    HMENU hMenu, hSubMenu;
    MENUITEMINFOW mii;
    unsigned int i;

    /* get the File menu */
    hMenu = GetMenu(hWnd);

    if (!hMenu)
        return;

    hSubMenu = GetSubMenu(hMenu, 0);

    if (!hSubMenu)
        return;

    /* loop and free the item data */
    for (i = IDM_CPANEL_APPLET_BASE; i <= IDM_CPANEL_APPLET_BASE + panel->total_subprogs; i++)
    {
        mii.cbSize = sizeof(MENUITEMINFOW);
        mii.fMask = MIIM_DATA;

        if (!GetMenuItemInfoW(hSubMenu, i, FALSE, &mii))
            continue;

        free((void *)mii.dwItemData);
    }
}

static void Control_UpdateListViewStyle(CPanel *panel, UINT style, UINT id)
{
    HMENU hMenu, hSubMenu;

    SetWindowLongW(panel->hWndListView, GWL_STYLE, LISTVIEW_DEFSTYLE | style);

    /* update the menu */
    hMenu = GetMenu(panel->hWnd);
    hSubMenu = GetSubMenu(hMenu, 1);

    CheckMenuRadioItem(hSubMenu, FCIDM_SHVIEW_BIGICON, FCIDM_SHVIEW_REPORTVIEW,
        id, MF_BYCOMMAND);
}

static CPlItem* Control_GetCPlItem_From_MenuID(HWND hWnd, UINT id)
{
    HMENU hMenu, hSubMenu;
    MENUITEMINFOW mii;

    /* retrieve the CPlItem structure from the menu item data */
    hMenu = GetMenu(hWnd);

    if (!hMenu)
        return NULL;

    hSubMenu = GetSubMenu(hMenu, 0);

    if (!hSubMenu)
        return NULL;

    mii.cbSize = sizeof(MENUITEMINFOW);
    mii.fMask = MIIM_DATA;

    if (!GetMenuItemInfoW(hSubMenu, id, FALSE, &mii))
        return NULL;

    return (CPlItem *) mii.dwItemData;
}

static CPlItem* Control_GetCPlItem_From_ListView(CPanel *panel)
{
    LVITEMW lvItem;
    int selitem;

    selitem = SendMessageW(panel->hWndListView, LVM_GETNEXTITEM, -1, LVNI_FOCUSED
        | LVNI_SELECTED);

    if (selitem != -1)
    {
        lvItem.iItem = selitem;
        lvItem.mask = LVIF_PARAM;

        if (SendMessageW(panel->hWndListView, LVM_GETITEMW, 0, (LPARAM) &lvItem))
            return (CPlItem *) lvItem.lParam;
    }

    return NULL;
}

static void Control_StartApplet(HWND hWnd, CPlItem *item)
{
    WCHAR param[12];

    /* execute the applet if item is valid */
    if (item)
    {
        swprintf(param, ARRAY_SIZE(param), L"@%d", item->id);
        ShellExecuteW(hWnd, L"cplopen", item->applet->cmd, param, NULL, SW_SHOW);
    }
}

static LRESULT WINAPI	Control_WndProc(HWND hWnd, UINT wMsg,
					WPARAM lParam1, LPARAM lParam2)
{
   CPanel*	panel = (CPanel*)GetWindowLongPtrW(hWnd, 0);

   if (panel || wMsg == WM_CREATE) {
      switch (wMsg) {
      case WM_CREATE:
	 Control_WndProc_Create(hWnd, (CREATESTRUCTW*)lParam2);
	 return 0;
      case WM_DESTROY:
         {
             CPlApplet *applet, *next;
             LIST_FOR_EACH_ENTRY_SAFE( applet, next, &panel->applets, CPlApplet, entry )
                 Control_UnloadApplet(applet);
         }
         Control_FreeCPlItems(hWnd, panel);
         PostQuitMessage(0);
	 break;
      case WM_COMMAND:
         switch (LOWORD(lParam1))
         {
             case IDM_CPANEL_EXIT:
                 SendMessageW(hWnd, WM_CLOSE, 0, 0);
                 return 0;

             case IDM_CPANEL_ABOUT:
                 {
                     WCHAR appName[MAX_STRING_LEN];
                     HICON icon = LoadImageW(shell32_hInstance, MAKEINTRESOURCEW(IDI_SHELL_CONTROL_PANEL),
                                             IMAGE_ICON, 48, 48, LR_SHARED);

                     LoadStringW(shell32_hInstance, IDS_CPANEL_TITLE, appName, ARRAY_SIZE(appName));
                     ShellAboutW(hWnd, appName, NULL, icon);

                     return 0;
                 }

             case FCIDM_SHVIEW_BIGICON:
                 Control_UpdateListViewStyle(panel, LVS_ICON, FCIDM_SHVIEW_BIGICON);
                 return 0;

             case FCIDM_SHVIEW_SMALLICON:
                 Control_UpdateListViewStyle(panel, LVS_SMALLICON, FCIDM_SHVIEW_SMALLICON);
                 return 0;

             case FCIDM_SHVIEW_LISTVIEW:
                 Control_UpdateListViewStyle(panel, LVS_LIST, FCIDM_SHVIEW_LISTVIEW);
                 return 0;

             case FCIDM_SHVIEW_REPORTVIEW:
                 Control_UpdateListViewStyle(panel, LVS_REPORT, FCIDM_SHVIEW_REPORTVIEW);
                 return 0;

             default:
                 /* check if this is an applet */
                 if ((LOWORD(lParam1) >= IDM_CPANEL_APPLET_BASE) &&
                     (LOWORD(lParam1) <= IDM_CPANEL_APPLET_BASE + panel->total_subprogs))
                 {
                     Control_StartApplet(hWnd, Control_GetCPlItem_From_MenuID(hWnd, LOWORD(lParam1)));
                     return 0;
                 }

                 break;
         }

         break;

      case WM_NOTIFY:
      {
          LPNMHDR nmh = (LPNMHDR) lParam2;

          switch (nmh->idFrom)
          {
              case IDC_LISTVIEW:
                  switch (nmh->code)
                  {
                      case NM_RETURN:
                      case NM_DBLCLK:
                      {
                          Control_StartApplet(hWnd, Control_GetCPlItem_From_ListView(panel));
                          return 0;
                      }
                      case LVN_ITEMCHANGED:
                      {
                          CPlItem *item = Control_GetCPlItem_From_ListView(panel);

                          /* update the status bar if item is valid */
                          if (item)
                              SetWindowTextW(panel->hWndStatusBar, item->applet->info[item->id].info);
                          else
                              SetWindowTextW(panel->hWndStatusBar, NULL);

                          return 0;
                      }
                  }

                  break;
          }

          break;
      }

      case WM_MENUSELECT:
          /* check if this is an applet */
          if ((LOWORD(lParam1) >= IDM_CPANEL_APPLET_BASE) &&
              (LOWORD(lParam1) <= IDM_CPANEL_APPLET_BASE + panel->total_subprogs))
          {
              CPlItem *item = Control_GetCPlItem_From_MenuID(hWnd, LOWORD(lParam1));

              /* update the status bar if item is valid */
              if (item)
                  SetWindowTextW(panel->hWndStatusBar, item->applet->info[item->id].info);
          }
          else if ((HIWORD(lParam1) == 0xFFFF) && (lParam2 == 0))
          {
              /* reset status bar description to that of the selected icon */
              CPlItem *item = Control_GetCPlItem_From_ListView(panel);

              if (item)
                  SetWindowTextW(panel->hWndStatusBar, item->applet->info[item->id].info);
              else
                  SetWindowTextW(panel->hWndStatusBar, NULL);

              return 0;
          }
          else
              SetWindowTextW(panel->hWndStatusBar, NULL);

          return 0;

      case WM_SIZE:
      {
          HDWP hdwp;
          RECT sb;

          hdwp = BeginDeferWindowPos(2);

          if (hdwp == NULL)
              break;

          GetClientRect(panel->hWndStatusBar, &sb);

          hdwp = DeferWindowPos(hdwp, panel->hWndListView, NULL, 0, 0,
              LOWORD(lParam2), HIWORD(lParam2) - (sb.bottom - sb.top),
              SWP_NOZORDER | SWP_NOMOVE);

          if (hdwp == NULL)
              break;

          hdwp = DeferWindowPos(hdwp, panel->hWndStatusBar, NULL, 0, 0,
              LOWORD(lParam2), LOWORD(lParam1), SWP_NOZORDER | SWP_NOMOVE);

          if (hdwp != NULL)
              EndDeferWindowPos(hdwp);

          return 0;
      }
     }
   }

   return DefWindowProcW(hWnd, wMsg, lParam1, lParam2);
}

static void    Control_DoInterface(CPanel* panel, HWND hWnd, HINSTANCE hInst)
{
    WNDCLASSEXW wc;
    MSG		msg;
    WCHAR appName[MAX_STRING_LEN];

    LoadStringW(shell32_hInstance, IDS_CPANEL_TITLE, appName, ARRAY_SIZE(appName));

    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW|CS_VREDRAW;
    wc.lpfnWndProc = Control_WndProc;
    wc.cbClsExtra = 0;
    wc.cbWndExtra = sizeof(CPlApplet*);
    wc.hInstance = panel->hInst = hInst;
    wc.hIcon = LoadIconW( shell32_hInstance, MAKEINTRESOURCEW(IDI_SHELL_CONTROL_PANEL) );
    wc.hCursor = LoadCursorW( 0, (LPWSTR)IDC_ARROW );
    wc.hbrBackground = GetStockObject(WHITE_BRUSH);
    wc.lpszMenuName = NULL;
    wc.lpszClassName = L"Shell_Control_WndClass";
    wc.hIconSm = LoadImageW( shell32_hInstance, MAKEINTRESOURCEW(IDI_SHELL_CONTROL_PANEL), IMAGE_ICON,
                             GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);

    if (!RegisterClassExW(&wc)) return;

    CreateWindowExW(0, wc.lpszClassName, appName,
		    WS_OVERLAPPEDWINDOW | WS_VISIBLE,
		    CW_USEDEFAULT, CW_USEDEFAULT,
		    CW_USEDEFAULT, CW_USEDEFAULT,
		    hWnd, NULL, hInst, panel);
    if (!panel->hWnd) return;

    while (GetMessageW(&msg, 0, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static void Control_RegisterRegistryApplets(HWND hWnd, CPanel *panel, HKEY hkey_root, LPCWSTR szRepPath)
{
    WCHAR name[MAX_PATH];
    WCHAR value[MAX_PATH];
    HKEY hkey;

    if (RegOpenKeyW(hkey_root, szRepPath, &hkey) == ERROR_SUCCESS)
    {
        int idx = 0;

        for(;; ++idx)
        {
            DWORD nameLen = MAX_PATH;
            DWORD valueLen = MAX_PATH;

            if (RegEnumValueW(hkey, idx, name, &nameLen, NULL, NULL, (LPBYTE)value, &valueLen) != ERROR_SUCCESS)
                break;

            Control_LoadApplet(hWnd, value, panel);
        }
        RegCloseKey(hkey);
    }
}

static	void	Control_DoWindow(CPanel* panel, HWND hWnd, HINSTANCE hInst)
{
    HANDLE		h;
    WIN32_FIND_DATAW	fd;
    WCHAR		buffer[MAX_PATH];
    WCHAR *p;

    /* first add .cpl files in the system directory */
    GetSystemDirectoryW( buffer, MAX_PATH );
    p = buffer + lstrlenW(buffer);
    *p++ = '\\';
    lstrcpyW(p, L"*.cpl");

    if ((h = FindFirstFileW(buffer, &fd)) != INVALID_HANDLE_VALUE) {
        do {
	   lstrcpyW(p, fd.cFileName);
	   Control_LoadApplet(hWnd, buffer, panel);
	} while (FindNextFileW(h, &fd));
	FindClose(h);
    }

    /* now check for cpls in the registry */
    Control_RegisterRegistryApplets(hWnd, panel, HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Control Panel\\Cpls");
    Control_RegisterRegistryApplets(hWnd, panel, HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Control Panel\\Cpls");

    Control_DoInterface(panel, hWnd, hInst);
}

/* win4wine: as Windows 7 (measured with Date and Time): the applet's windows
 * are owned by a hidden "RunDLL" window with the applet's name, whose class
 * icons are the applet's, and the process's dialogs have the applet's icon as
 * their class's small icon, which their captions show. */
static HWND win7_stub;

/* The applet's own top-level windows under the stub are on the taskbar
 * (Windows 7's Date and Time has WS_EX_APPWINDOW, which its sheet lacks
 * elsewhere). */
static LRESULT CALLBACK win7_stub_hook(int code, WPARAM wparam, LPARAM lparam)
{
    const CWPSTRUCT *msg = (const CWPSTRUCT *)lparam;
    if (code == HC_ACTION && msg->message == WM_CREATE && msg->lParam)
    {
        const CREATESTRUCTW *cs = (const CREATESTRUCTW *)msg->lParam;
        if (!(cs->style & WS_CHILD) && cs->hwndParent && cs->hwndParent == win7_stub)
            SetWindowLongW(msg->hwnd, GWL_EXSTYLE, GetWindowLongW(msg->hwnd, GWL_EXSTYLE) | WS_EX_APPWINDOW);
    }
    return CallNextHookEx(NULL, code, wparam, lparam);
}

static HWND win7_stub_window(const struct applet_info *info)
{
    static const WCHAR class_name[] = L"RunDLL";
    int cx = GetSystemMetrics(SM_CXSMICON), cy = GetSystemMetrics(SM_CYSMICON);
    HICON small_icon = info->icon ? CopyImage(info->icon, IMAGE_ICON, cx, cy, LR_COPYFROMRESOURCE) : NULL;
    WNDCLASSEXW wc = {sizeof(wc)};
    HWND stub, dialog;

    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = shell32_hInstance;
    wc.hIcon = info->icon;
    wc.hIconSm = small_icon;
    wc.hCursor = LoadCursorW(NULL, (LPWSTR)IDC_ARROW);
    wc.lpszClassName = class_name;
    RegisterClassExW(&wc);
    /* At the next default position, which the applet's dialog takes (Windows 7:
     * three applets opened one after another at (117,75), (156,100), (195,125),
     * the dialogs too). */
    stub = CreateWindowExW(0, class_name, info->name, WS_OVERLAPPED | WS_CAPTION | WS_CLIPSIBLINGS,
                           CW_USEDEFAULT, CW_USEDEFAULT, 0, 0, NULL, NULL, shell32_hInstance, NULL);
    if (small_icon && (dialog = CreateWindowExW(0, (LPCWSTR)WC_DIALOG, NULL, WS_POPUP, 0, 0, 0, 0,
                                           NULL, NULL, shell32_hInstance, NULL)))
    {
        SetClassLongPtrW(dialog, GCLP_HICONSM, (LONG_PTR)small_icon);
        DestroyWindow(dialog);
    }
    return stub;
}

/* win4wine: the parsing path of a Control Panel item by its canonical name
 * (the System.ApplicationName of a class in the Control Panel's namespace),
 * with PAGE after it, under All Control Panel Items as Windows 7's
 * IOpenControlPanel opens it ("::{26EE0668-...}\0\::{CLSID}\PAGE"); the
 * Control Panel's own path without a name. */
static HRESULT win7_cp_path(const WCHAR *name, const WCHAR *page, WCHAR *path, UINT len)
{
    static const WCHAR namespace[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\ControlPanel\\NameSpace";
    WCHAR clsid[40], value[MAX_PATH], key_name[80];
    HKEY key;
    DWORD i, size;
    BOOL found = FALSE;

    if (!path || !len) return E_INVALIDARG;
    if (!name || !*name)
    {
        if (len < ARRAY_SIZE(L"::{26EE0668-A00A-44D7-9371-BEB064C98683}")) return E_NOT_SUFFICIENT_BUFFER;
        lstrcpyW(path, L"::{26EE0668-A00A-44D7-9371-BEB064C98683}");
        return S_OK;
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, namespace, 0, KEY_READ, &key)) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    for (i = 0; !found; i++)
    {
        size = ARRAY_SIZE(clsid);
        if (RegEnumKeyExW(key, i, clsid, &size, NULL, NULL, NULL, NULL)) break;
        if (clsid[0] != '{') continue;
        swprintf(key_name, ARRAY_SIZE(key_name), L"CLSID\\%s", clsid);
        size = sizeof(value);
        if (!RegGetValueW(HKEY_CLASSES_ROOT, key_name, L"System.ApplicationName", RRF_RT_REG_SZ, NULL, value, &size)
                && !wcsicmp(value, name))
            found = TRUE;
    }
    RegCloseKey(key);
    if (!found) return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
    if (swprintf(path, len, page && *page ? L"::{26EE0668-A00A-44D7-9371-BEB064C98683}\\0\\::%s\\%s"
                                          : L"::{26EE0668-A00A-44D7-9371-BEB064C98683}\\0\\::%s", clsid, page) < 0)
        return E_NOT_SUFFICIENT_BUFFER;
    return S_OK;
}

/* win4wine: runs the command of a Control Panel item that has one (its
 * class's Shell\Open\Command, such as Sound's "rundll32 shell32.dll,
 * Control_RunDLL mmsys.cpl"), with " ,PAGE" after it as Windows 7 does
 * (IOpenControlPanel::Open(L"Microsoft.Sound", L"2") runs
 * "...Control_RunDLL C:\Windows\System32\mmsys.cpl ,2"). FALSE if the
 * class has no command. */
static BOOL win7_run_cp_command(const WCHAR *path, const WCHAR *page, HRESULT *hr)
{
    static const WCHAR prefix[] = L"::{26EE0668-A00A-44D7-9371-BEB064C98683}\\0\\::";
    WCHAR key_name[80], *command;
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi;
    DWORD size = 0;

    if (wcsncmp(path, prefix, ARRAY_SIZE(prefix) - 1)) return FALSE;
    swprintf(key_name, ARRAY_SIZE(key_name), L"CLSID\\%.38s\\Shell\\Open\\Command", path + ARRAY_SIZE(prefix) - 1);
    if (RegGetValueW(HKEY_CLASSES_ROOT, key_name, NULL, RRF_RT_REG_SZ, NULL, NULL, &size) || size <= sizeof(WCHAR))
        return FALSE;
    size += (page ? wcslen(page) + 2 : 0) * sizeof(WCHAR);
    if (!(command = malloc(size)))
    {
        *hr = E_OUTOFMEMORY;
        return TRUE;
    }
    if (RegGetValueW(HKEY_CLASSES_ROOT, key_name, NULL, RRF_RT_REG_SZ, NULL, command, &size))
    {
        free(command);
        return FALSE;
    }
    if (page && *page)
    {
        lstrcatW(command, L" ,");
        lstrcatW(command, page);
    }
    TRACE("%s -> %s\n", debugstr_w(path), debugstr_w(command));
    *hr = S_OK;
    if (CreateProcessW(NULL, command, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else *hr = HRESULT_FROM_WIN32(GetLastError());
    free(command);
    return TRUE;
}

/* win4wine: the copy of Wine's control.exe that the prefix keeps under a name
 * that gets Windows 7's DLLs (w4w win7 stage). */
static const WCHAR win7_control[] = L"C:\\w7\\w7-control.exe";

/* win4wine: runs applet INDEX of FILE with PARAMS in win7_control
 * ("/applet"), and waits for it as for an applet run here. */
static BOOL win7_run_applet_in_shell(const WCHAR *file, int index, const WCHAR *params)
{
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    WCHAR *cmdline;
    size_t len;
    BOOL ok;

    if (GetFileAttributesW(win7_control) == INVALID_FILE_ATTRIBUTES) return FALSE;
    len = wcslen(win7_control) + wcslen(file) + wcslen(params) + 32;
    if (!(cmdline = malloc(len * sizeof(WCHAR)))) return FALSE;
    swprintf(cmdline, len, L"\"%s\" /applet %d \"%s\" %s", win7_control, index, file, params);
    TRACE("%s\n", debugstr_w(cmdline));
    ok = CreateProcessW(win7_control, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi);
    free(cmdline);
    if (!ok) return FALSE;
    WaitForSingleObject(pi.hProcess, INFINITE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

/* win4wine: opens a Control Panel item (and its page) as Windows 7's
 * IOpenControlPanel::Open: an item with a command runs it, the others open
 * in the shell's Control Panel window. */
static HRESULT win7_open_cp_item(const WCHAR *name, const WCHAR *page)
{
    WCHAR path[MAX_PATH], command[MAX_PATH + 8];
    HRESULT hr;

    /* A page that is a query ("?Theme=<path>": desk.cpl opening a .theme
     * file) stays in the Control Panel window's location in Windows 7
     * (measured: Personalization's pageThemeHub, which applies the theme);
     * a parsing name cannot carry it. Windows 7's own object opens it, in
     * the copy of Wine's control.exe that the prefix keeps under a name that
     * gets Windows 7's DLLs (w4w win7 stage), as "control /name /page". */
    if (page && *page == '?')
    {
        const WCHAR *app = win7_control;
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi;
        WCHAR *cmdline;
        size_t len;

        if (GetFileAttributesW(app) == INVALID_FILE_ATTRIBUTES) return E_FAIL;
        len = wcslen(app) + wcslen(name) + wcslen(page) + 32;
        if (!(cmdline = malloc(len * sizeof(WCHAR)))) return E_OUTOFMEMORY;
        swprintf(cmdline, len, L"\"%s\" /name \"%s\" /page \"%s\"", app, name, page);
        TRACE("%s\n", debugstr_w(cmdline));
        hr = CreateProcessW(app, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi) ? S_OK : E_FAIL;
        free(cmdline);
        if (SUCCEEDED(hr))
        {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        return hr;
    }
    if (FAILED(hr = win7_cp_path(name, NULL, path, ARRAY_SIZE(path)))) return hr;
    if (win7_run_cp_command(path, page, &hr)) return hr;
    if (FAILED(hr = win7_cp_path(name, page, path, ARRAY_SIZE(path)))) return hr;
    swprintf(command, ARRAY_SIZE(command), L"shell:%s", path);
    TRACE("%s %s -> %s\n", debugstr_w(name), debugstr_w(page), debugstr_w(command));
    if ((INT_PTR)ShellExecuteW(NULL, NULL, L"explorer.exe", command, NULL, SW_SHOWNORMAL) <= 32) return E_FAIL;
    return S_OK;
}

/* win4wine: opens Windows 7's Power Options page (powercpl.dll's Control
 * Panel item) in the shell's Control Panel window, when it is registered. */
static BOOL win7_power_options_page(void)
{
    HKEY key;

    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, L"CLSID\\{025A5937-A6BE-4686-A844-36FE4BEC8B6D}\\Instance", 0,
                      KEY_READ, &key))
        return FALSE;
    RegCloseKey(key);
    return (INT_PTR)ShellExecuteW(NULL, NULL, L"explorer.exe", L"shell:::{025A5937-A6BE-4686-A844-36FE4BEC8B6D}",
                                  NULL, SW_SHOWNORMAL) > 32;
}

static	void	Control_DoLaunch(CPanel* panel, HWND hWnd, LPCWSTR wszCmd)
   /* forms to parse:
    *	foo.cpl,@sp,str
    *	foo.cpl,@sp
    *	foo.cpl,,str
    *	foo.cpl @sp
    *	foo.cpl str
    *   "a path\foo.cpl"
    */
{
    LPWSTR	buffer;
    LPWSTR	beg = NULL;
    LPWSTR	end;
    WCHAR	ch;
    LPWSTR       ptr;
    signed 	sp = -1;
    LPWSTR	extraPmtsBuf = NULL;
    LPWSTR	extraPmts = NULL;
    BOOL        quoted = FALSE;
    CPlApplet *applet;
    HHOOK       hook = NULL;
    WCHAR      *win7_applet_name = NULL, *win7_params = NULL;
    BOOL        positional = FALSE;

    buffer = malloc((wcslen(wszCmd) + 1) * sizeof(*wszCmd));
    if (!buffer) return;

    end = lstrcpyW(buffer, wszCmd);

    for (;;) {
        ch = *end;
        if (ch == '"') quoted = !quoted;
        if (!quoted && (ch == ' ' || ch == ',' || ch == '\0')) {
            *end = '\0';
            if (beg) {
                if (*beg == '@') {
                    sp = wcstol(beg + 1, NULL, 10);
                } else if (*beg == '\0') {
                    sp = -1;
                } else {
                    extraPmtsBuf = beg;
                }
            }
            if (ch == '\0') break;
            beg = end + 1;
            if (ch == ' ') while (end[1] == ' ') end++;
        }
        end++;
    }
    while ((ptr = StrChrW(buffer, '"')))
	memmove(ptr, ptr+1, lstrlenW(ptr)*sizeof(WCHAR));

    /* now check for any quotes in extraPmtsBuf and remove */
    if (extraPmtsBuf != NULL)
    {
        beg = end = extraPmtsBuf;
        quoted = FALSE;

        for (;;) {
            ch = *end;
            if (ch == '"') quoted = !quoted;
            if (!quoted && (ch == ' ' || ch == ',' || ch == '\0')) {
                *end = '\0';
                if (beg) {
                    if (*beg != '\0') {
                        extraPmts = beg;
                    }
                }
                if (ch == '\0') break;
                beg = end + 1;
                if (ch == ' ') while (end[1] == ' ') end++;
            }
            end++;
        }

        while ((ptr = StrChrW(extraPmts, '"')))
            memmove(ptr, ptr+1, lstrlenW(ptr)*sizeof(WCHAR));

        if (extraPmts == NULL)
            extraPmts = extraPmtsBuf;
    }

    /* win4wine: as Windows 7 (measured with an applet that logs its
     * messages), "file.cpl,applet,parameters" is read by position: the file
     * ends at the first comma, or at a space after ".cpl" ("desk.cpl
     * desk,@Themes /Action:OpenTheme /file:"%1"" opens a .theme file); the
     * applet field (a name, or @ and its number; the first applet when it
     * names none) runs to the next comma; the rest goes to the applet as it
     * is, quotes included, even when it starts with @ (Personalization's
     * Window Color runs "desk.cpl,Advanced,@Advanced"). Without that second
     * comma the applet gets no parameters. */
    if (win4wine_shell() == WIN4WINE_SHELL_WIN7 && (win7_params = wcsdup(wszCmd)))
    {
        WCHAR *file = win7_params, *field = NULL, *params = NULL, *p, *cpl;
        BOOL in_quotes = FALSE;

        while (*file == ' ') file++;
        for (p = file; *p; p++)
        {
            if (*p == '"') in_quotes = !in_quotes;
            else if (*p == ',' && !in_quotes) break;
        }
        if (*p) { *p = 0; field = p + 1; }
        /* "file.cpl applet": the file ends after its extension */
        for (cpl = file; (cpl = StrStrIW(cpl, L".cpl")); cpl += 4)
        {
            WCHAR *after = cpl + 4;

            if (*after == '"') after++;
            if (*after != ' ') continue;
            *after = 0;
            for (p = after + 1; *p == ' '; p++);
            if (*p)
            {
                /* the applet field begins here and ends at the comma that
                 * ended the file; the rest are the parameters */
                params = field;
                field = p;
            }
            break;
        }
        if (field && !params)
        {
            in_quotes = FALSE;
            for (p = field; *p; p++)
            {
                if (*p == '"') in_quotes = !in_quotes;
                else if (*p == ',' && !in_quotes) break;
            }
            if (*p) { *p = 0; params = p + 1; }
        }

        lstrcpyW(buffer, file);
        while ((ptr = StrChrW(buffer, '"')))
            memmove(ptr, ptr + 1, lstrlenW(ptr) * sizeof(WCHAR));
        for (p = buffer + lstrlenW(buffer); p > buffer && p[-1] == ' '; p--) p[-1] = 0;

        win7_applet_name = NULL;
        sp = -1;
        if (field)
        {
            while (*field == ' ') field++;
            for (p = field + lstrlenW(field); p > field && p[-1] == ' '; p--) p[-1] = 0;
            if (*field == '@') sp = wcstol(field + 1, NULL, 10);
            else if (*field) win7_applet_name = field;
        }
        extraPmts = params && *params ? params : NULL;
        positional = TRUE;
    }

    /* Now check if there had been a numerical value in the extra params */
    if (!positional && (extraPmts) && (*extraPmts == '@') && (sp == -1)) {
        sp = wcstol(extraPmts + 1, NULL, 10);
    }

    TRACE("cmd %s, extra %s, sp %d\n", debugstr_w(buffer), debugstr_w(extraPmts), sp);

    applet = Control_LoadApplet(hWnd, buffer, panel);
    if (applet)
    {
        if (positional)
        {
            if (sp == -1 && win7_applet_name)
            {
                for (sp = 0; sp < applet->count; sp++)
                    if (!StrCmpIW(win7_applet_name, applet->info[sp].name)) break;
            }
            if (sp < 0) sp = 0;
        }
        /* we've been given a textual parameter (or none at all) */
        else if (sp == -1) {
            while ((++sp) != applet->count) {
                TRACE("sp %d, name %s\n", sp, debugstr_w(applet->info[sp].name));

                if (StrCmpIW(extraPmts, applet->info[sp].name) == 0)
                    break;
            }
            /* win4wine: as Windows 7, an applet's name only chooses the applet
             * (Control Panel's items open "file.cpl",name); it is not passed
             * to the applet as its parameters. */
            if (sp < applet->count && win4wine_shell() == WIN4WINE_SHELL_WIN7)
                extraPmts = NULL;
        }

        if (sp >= applet->count) {
            WARN("Out of bounds (%u >= %u), setting to 0\n", sp, applet->count);
            sp = 0;
        }

        if (win4wine_shell() == WIN4WINE_SHELL_WIN7)
        {
            HWND stub = win7_stub_window(&applet->info[sp]);
            if (stub) applet->hWnd = win7_stub = stub;
            hook = SetWindowsHookExW(WH_CALLWNDPROC, win7_stub_hook, NULL, GetCurrentThreadId());
        }

        if (win4wine_shell() == WIN4WINE_SHELL_WIN7)
        {
            /* win4wine: as Windows 7 (measured with an applet that logs its
             * messages): parameters go with CPL_STARTWPARMSW, then with
             * CPL_STARTWPARMSA when the applet does not take them; without
             * parameters, CPL_DBLCLK only (Wine sends CPL_STARTWPARMSW with
             * no parameters, which Windows 7's applets do not expect). */
            BOOL handled = FALSE;

            /* win4wine: Power Options without parameters is its Control Panel
             * page on Windows 7 ("control powercfg.cpl"), which the applet does
             * not open: the shell's Control Panel window opens it, when
             * powercpl.dll's page is there. Without it, the session opens the
             * advanced settings, as "powercfg.cpl,,3". */
            if ((!extraPmts || !*extraPmts) && !wcsicmp(PathFindFileNameW(buffer), L"powercfg.cpl"))
            {
                if (win7_power_options_page())
                    handled = TRUE;
                else
                    extraPmts = (WCHAR *)L"3";
            }

            /* win4wine: Display without parameters, or with its old Settings
             * tabs (3, 4), is the screen resolution page of Display's Control
             * Panel item on Windows 7 (measured: the applet itself opens Window
             * Color and Appearance for these). */
            if (!handled && !wcsicmp(PathFindFileNameW(buffer), L"desk.cpl")
                    && (!extraPmts || !*extraPmts || !wcscmp(extraPmts, L"3") || !wcscmp(extraPmts, L"4")))
                handled = SUCCEEDED(win7_open_cp_item(L"Microsoft.Display", L"Settings"));

            /* win4wine: Display opening a .theme or .themepack file
             * ("/Action:OpenTheme /file:...") runs in Windows 7's shell32:
             * its themeui.dll creates classes that only that shell32 has, and
             * crashed here without them (with a slide show theme current). */
            if (!handled && extraPmts && !wcsicmp(PathFindFileNameW(buffer), L"desk.cpl")
                    && StrStrIW(extraPmts, L"/Action:"))
                handled = win7_run_applet_in_shell(buffer, sp, extraPmts);

            if (!handled && extraPmts)
            {
                handled = applet->proc(applet->hWnd, CPL_STARTWPARMSW, sp, (LPARAM)extraPmts);
                if (!handled)
                {
                    int len = WideCharToMultiByte(CP_ACP, 0, extraPmts, -1, NULL, 0, NULL, NULL);
                    char *params = malloc(len);

                    if (params)
                    {
                        WideCharToMultiByte(CP_ACP, 0, extraPmts, -1, params, len, NULL, NULL);
                        handled = applet->proc(applet->hWnd, CPL_STARTWPARMSA, sp, (LPARAM)params);
                        free(params);
                    }
                }
            }
            if (!handled)
                applet->proc(applet->hWnd, CPL_DBLCLK, sp, applet->info[sp].data);
        }
        else if (!applet->proc(applet->hWnd, CPL_STARTWPARMSW, sp, (LPARAM)extraPmts))
            applet->proc(applet->hWnd, CPL_DBLCLK, sp, applet->info[sp].data);

        if (hook) UnhookWindowsHookEx(hook);
        if (applet->hWnd != hWnd)
        {
            DestroyWindow(applet->hWnd);
            applet->hWnd = hWnd;
        }
        Control_UnloadApplet(applet);
    }

    free(win7_params);
    free(buffer);
}

/*************************************************************************
 * Control_RunDLLW			[SHELL32.@]
 *
 */
void WINAPI Control_RunDLLW(HWND hWnd, HINSTANCE hInst, LPCWSTR cmd, DWORD nCmdShow)
{
    CPanel	panel;

    TRACE("(%p, %p, %s, 0x%08lx)\n",
	  hWnd, hInst, debugstr_w(cmd), nCmdShow);

    memset(&panel, 0, sizeof(panel));
    list_init( &panel.applets );

    if (!cmd || !*cmd) {
        Control_DoWindow(&panel, hWnd, hInst);
    } else {
        Control_DoLaunch(&panel, hWnd, cmd);
    }
}

/*************************************************************************
 * Control_RunDLLA			[SHELL32.@]
 *
 */
void WINAPI Control_RunDLLA(HWND hWnd, HINSTANCE hInst, LPCSTR cmd, DWORD nCmdShow)
{
    DWORD len = MultiByteToWideChar(CP_ACP, 0, cmd, -1, NULL, 0 );
    WCHAR *wszCmd = malloc(len * sizeof(WCHAR));
    if (wszCmd && MultiByteToWideChar(CP_ACP, 0, cmd, -1, wszCmd, len ))
    {
        Control_RunDLLW(hWnd, hInst, wszCmd, nCmdShow);
    }
    free(wszCmd);
}

/*************************************************************************
 * Control_FillCache_RunDLLW			[SHELL32.@]
 *
 */
HRESULT WINAPI Control_FillCache_RunDLLW(HWND hWnd, HANDLE hModule, DWORD w, DWORD x)
{
    FIXME("%p %p 0x%08lx 0x%08lx stub\n", hWnd, hModule, w, x);
    return S_OK;
}

/*************************************************************************
 * Control_FillCache_RunDLLA			[SHELL32.@]
 *
 */
HRESULT WINAPI Control_FillCache_RunDLLA(HWND hWnd, HANDLE hModule, DWORD w, DWORD x)
{
    return Control_FillCache_RunDLLW(hWnd, hModule, w, x);
}

/*************************************************************************
 * CallCPLEntry16				[SHELL32.166]
 *
 * called by desk.cpl on "Advanced" with:
 * hMod("DeskCp16.Dll"), pFunc("CplApplet"), 0, 1, 0xc, 0
 *
 */
DWORD WINAPI CallCPLEntry16(HMODULE hMod, FARPROC pFunc, DWORD dw3, DWORD dw4, DWORD dw5, DWORD dw6)
{
    FIXME("(%p, %p, %08lx, %08lx, %08lx, %08lx): stub.\n", hMod, pFunc, dw3, dw4, dw5, dw6);
    return 0x0deadbee;
}

/*************************************************************************
 * RunDLL_CallEntry16        [SHELL32.122]
 * Manually relay this function to make Tages Protection v5 happy
 */
void WINAPI RunDLL_CallEntry16( DWORD proc, HWND hwnd, HINSTANCE inst,
                                LPCSTR cmdline, INT cmdshow )
{
    static HMODULE shell16 = NULL;
    static void (WINAPI *pRunDLL_CallEntry16)( DWORD proc, HWND hwnd, HINSTANCE inst,
                                               LPCSTR cmdline, INT cmdshow ) = NULL;

    if (!pRunDLL_CallEntry16)
    {
        if (!shell16 && !(shell16 = LoadLibraryA( "shell.dll16" )))
            return;
        if (!(pRunDLL_CallEntry16 = (void *)GetProcAddress( shell16, "RunDLL_CallEntry16" )))
            return;
    }

    pRunDLL_CallEntry16( proc, hwnd, inst, cmdline, cmdshow );
}

/* Display Control Panel HTML Extensions ({3FC0B520-68A9-11D0-8D77-00C04FD70822},
 * CDeskHtmlProp in Windows 7's public symbols), which Windows 7's themeui
 * asks shell32 for (IID_IBasePropPage) when it opens Window Color and
 * Appearance. Windows 7's IBasePropPage is undocumented; the method order is
 * that of CDeskHtmlProp's vtable in Windows 7's shell32 (from its public
 * symbols): IShellPropSheetExt's AddPages and ReplacePage, then
 * GetAdvancedDialog and OnApply. Windows 7's dialogs need no page or
 * advanced dialog from it, so this one has none. */
static const GUID IID_IBasePropPage = {0xb34e525b, 0x9eb4, 0x433b, {0x8e, 0x0f, 0x01, 0x9c, 0x4f, 0x21, 0xd7, 0xe7}};

typedef struct IBasePropPage IBasePropPage;
typedef struct
{
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IBasePropPage *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(IBasePropPage *);
    ULONG (STDMETHODCALLTYPE *Release)(IBasePropPage *);
    HRESULT (STDMETHODCALLTYPE *AddPages)(IBasePropPage *, LPFNADDPROPSHEETPAGE, LPARAM);
    HRESULT (STDMETHODCALLTYPE *ReplacePage)(IBasePropPage *, UINT, LPFNADDPROPSHEETPAGE, LPARAM);
    HRESULT (STDMETHODCALLTYPE *GetAdvancedDialog)(IBasePropPage *, IUnknown **);
    HRESULT (STDMETHODCALLTYPE *OnApply)(IBasePropPage *, int);
} IBasePropPageVtbl;
struct IBasePropPage { const IBasePropPageVtbl *lpVtbl; };

struct display_html_ext
{
    IBasePropPage IBasePropPage_iface;
    IObjectWithSite IObjectWithSite_iface;
    LONG ref;
    IUnknown *site;
};

static inline struct display_html_ext *html_ext_from_page(IBasePropPage *iface)
{
    return CONTAINING_RECORD(iface, struct display_html_ext, IBasePropPage_iface);
}

static inline struct display_html_ext *html_ext_from_site(IObjectWithSite *iface)
{
    return CONTAINING_RECORD(iface, struct display_html_ext, IObjectWithSite_iface);
}

static HRESULT STDMETHODCALLTYPE html_ext_QueryInterface(IBasePropPage *iface, REFIID riid, void **out)
{
    struct display_html_ext *ext = html_ext_from_page(iface);

    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IBasePropPage))
        *out = &ext->IBasePropPage_iface;
    else if (IsEqualIID(riid, &IID_IObjectWithSite))
        *out = &ext->IObjectWithSite_iface;
    else
    {
        FIXME("no interface %s\n", debugstr_guid(riid));
        *out = NULL;
        return E_NOINTERFACE;
    }
    InterlockedIncrement(&ext->ref);
    return S_OK;
}

static ULONG STDMETHODCALLTYPE html_ext_AddRef(IBasePropPage *iface)
{
    return InterlockedIncrement(&html_ext_from_page(iface)->ref);
}

static ULONG STDMETHODCALLTYPE html_ext_Release(IBasePropPage *iface)
{
    struct display_html_ext *ext = html_ext_from_page(iface);
    ULONG ref = InterlockedDecrement(&ext->ref);

    if (!ref)
    {
        if (ext->site) ext->site->lpVtbl->Release(ext->site);
        free(ext);
    }
    return ref;
}

static HRESULT STDMETHODCALLTYPE html_ext_AddPages(IBasePropPage *iface, LPFNADDPROPSHEETPAGE add, LPARAM param)
{
    TRACE("%p %p %Ix\n", iface, add, param);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE html_ext_ReplacePage(IBasePropPage *iface, UINT id, LPFNADDPROPSHEETPAGE replace, LPARAM param)
{
    TRACE("%p %u %p %Ix\n", iface, id, replace, param);
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE html_ext_GetAdvancedDialog(IBasePropPage *iface, IUnknown **dialog)
{
    TRACE("%p %p\n", iface, dialog);
    if (dialog) *dialog = NULL;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE html_ext_OnApply(IBasePropPage *iface, int apply)
{
    TRACE("%p %d\n", iface, apply);
    return S_OK;
}

static const IBasePropPageVtbl html_ext_vtbl =
{
    html_ext_QueryInterface, html_ext_AddRef, html_ext_Release,
    html_ext_AddPages, html_ext_ReplacePage, html_ext_GetAdvancedDialog, html_ext_OnApply,
};

static HRESULT WINAPI html_ext_site_QueryInterface(IObjectWithSite *iface, REFIID riid, void **out)
{
    return html_ext_QueryInterface(&html_ext_from_site(iface)->IBasePropPage_iface, riid, out);
}

static ULONG WINAPI html_ext_site_AddRef(IObjectWithSite *iface)
{
    return html_ext_AddRef(&html_ext_from_site(iface)->IBasePropPage_iface);
}

static ULONG WINAPI html_ext_site_Release(IObjectWithSite *iface)
{
    return html_ext_Release(&html_ext_from_site(iface)->IBasePropPage_iface);
}

static HRESULT WINAPI html_ext_SetSite(IObjectWithSite *iface, IUnknown *site)
{
    struct display_html_ext *ext = html_ext_from_site(iface);

    if (site) site->lpVtbl->AddRef(site);
    if (ext->site) ext->site->lpVtbl->Release(ext->site);
    ext->site = site;
    return S_OK;
}

static HRESULT WINAPI html_ext_GetSite(IObjectWithSite *iface, REFIID riid, void **out)
{
    struct display_html_ext *ext = html_ext_from_site(iface);

    *out = NULL;
    if (!ext->site) return E_FAIL;
    return ext->site->lpVtbl->QueryInterface(ext->site, riid, out);
}

static const IObjectWithSiteVtbl html_ext_site_vtbl =
{
    html_ext_site_QueryInterface, html_ext_site_AddRef, html_ext_site_Release,
    html_ext_SetSite, html_ext_GetSite,
};

HRESULT WINAPI DisplayHtmlExtensions_Constructor(IUnknown *outer, REFIID riid, void **out)
{
    struct display_html_ext *ext;
    HRESULT hr;

    *out = NULL;
    if (win4wine_shell() != WIN4WINE_SHELL_WIN7) return CLASS_E_CLASSNOTAVAILABLE;
    if (outer) return CLASS_E_NOAGGREGATION;
    if (!(ext = calloc(1, sizeof(*ext)))) return E_OUTOFMEMORY;
    ext->IBasePropPage_iface.lpVtbl = &html_ext_vtbl;
    ext->IObjectWithSite_iface.lpVtbl = &html_ext_site_vtbl;
    ext->ref = 1;
    hr = html_ext_QueryInterface(&ext->IBasePropPage_iface, riid, out);
    html_ext_Release(&ext->IBasePropPage_iface);
    return hr;
}

/* win4wine: Windows 7's Open Control Panel object
 * ({06622D85-6856-4460-8DE1-A81921B41C4B}, IOpenControlPanel, documented in
 * the Windows SDK), with which Windows 7's applets (desk.cpl: Personalization)
 * open Control Panel items by their canonical names. Windows 7 registers it
 * in shell32; programs with Wine's shell32 (rundll32) get this one, which
 * opens the item in the shell's Control Panel window. */
typedef enum { CPVIEW_CLASSIC = 0, CPVIEW_CATEGORY = 1 } CPVIEW;

typedef struct IOpenControlPanel IOpenControlPanel;
typedef struct IOpenControlPanelVtbl
{
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(IOpenControlPanel *iface, REFIID riid, void **out);
    ULONG (STDMETHODCALLTYPE *AddRef)(IOpenControlPanel *iface);
    ULONG (STDMETHODCALLTYPE *Release)(IOpenControlPanel *iface);
    HRESULT (STDMETHODCALLTYPE *Open)(IOpenControlPanel *iface, const WCHAR *name, const WCHAR *page, IUnknown *site);
    HRESULT (STDMETHODCALLTYPE *GetPath)(IOpenControlPanel *iface, const WCHAR *name, WCHAR *path, UINT len);
    HRESULT (STDMETHODCALLTYPE *GetCurrentView)(IOpenControlPanel *iface, CPVIEW *view);
} IOpenControlPanelVtbl;
struct IOpenControlPanel { const IOpenControlPanelVtbl *lpVtbl; };

static const IID IID_IOpenControlPanel = {0xd11ad862, 0x66de, 0x4df4, {0xbf, 0x6c, 0x1f, 0x56, 0x21, 0x99, 0x6a, 0xf1}};

struct open_control_panel
{
    IOpenControlPanel IOpenControlPanel_iface;
    LONG ref;
};

static inline struct open_control_panel *impl_from_IOpenControlPanel(IOpenControlPanel *iface)
{
    return CONTAINING_RECORD(iface, struct open_control_panel, IOpenControlPanel_iface);
}

static HRESULT STDMETHODCALLTYPE ocp_QueryInterface(IOpenControlPanel *iface, REFIID riid, void **out)
{
    if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_IOpenControlPanel))
    {
        *out = iface;
        iface->lpVtbl->AddRef(iface);
        return S_OK;
    }
    FIXME("no interface %s\n", debugstr_guid(riid));
    *out = NULL;
    return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE ocp_AddRef(IOpenControlPanel *iface)
{
    return InterlockedIncrement(&impl_from_IOpenControlPanel(iface)->ref);
}

static ULONG STDMETHODCALLTYPE ocp_Release(IOpenControlPanel *iface)
{
    struct open_control_panel *ocp = impl_from_IOpenControlPanel(iface);
    ULONG ref = InterlockedDecrement(&ocp->ref);

    if (!ref) free(ocp);
    return ref;
}

static HRESULT STDMETHODCALLTYPE ocp_Open(IOpenControlPanel *iface, const WCHAR *name, const WCHAR *page, IUnknown *site)
{
    TRACE("%s %s %p\n", debugstr_w(name), debugstr_w(page), site);
    return win7_open_cp_item(name, page);
}

static HRESULT STDMETHODCALLTYPE ocp_GetPath(IOpenControlPanel *iface, const WCHAR *name, WCHAR *path, UINT len)
{
    TRACE("%s %p %u\n", debugstr_w(name), path, len);
    return win7_cp_path(name, NULL, path, len);
}

static HRESULT STDMETHODCALLTYPE ocp_GetCurrentView(IOpenControlPanel *iface, CPVIEW *view)
{
    DWORD page = 0, size = sizeof(page);

    TRACE("%p\n", view);
    if (!view) return E_INVALIDARG;
    /* the Control Panel's "View by" (StartupPage 1: the icons of all items) */
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\ControlPanel",
                 L"StartupPage", RRF_RT_REG_DWORD, NULL, &page, &size);
    *view = page == 1 ? CPVIEW_CLASSIC : CPVIEW_CATEGORY;
    return S_OK;
}

static const IOpenControlPanelVtbl ocp_vtbl =
{
    ocp_QueryInterface,
    ocp_AddRef,
    ocp_Release,
    ocp_Open,
    ocp_GetPath,
    ocp_GetCurrentView,
};

HRESULT WINAPI OpenControlPanel_Constructor(IUnknown *outer, REFIID riid, void **out)
{
    struct open_control_panel *ocp;
    HRESULT hr;

    *out = NULL;
    if (win4wine_shell() != WIN4WINE_SHELL_WIN7) return CLASS_E_CLASSNOTAVAILABLE;
    if (outer) return CLASS_E_NOAGGREGATION;
    if (!(ocp = calloc(1, sizeof(*ocp)))) return E_OUTOFMEMORY;
    ocp->IOpenControlPanel_iface.lpVtbl = &ocp_vtbl;
    ocp->ref = 1;
    hr = ocp_QueryInterface(&ocp->IOpenControlPanel_iface, riid, out);
    ocp_Release(&ocp->IOpenControlPanel_iface);
    return hr;
}
