/*
 * Window theming support
 *
 * Copyright 2022 Zhiyi Zhang for CodeWeavers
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

#include "windef.h"
#include "winbase.h"
#include "wingdi.h"
#include "winuser.h"
#include "uxthemedll.h"
#include "vssym32.h"
#include "wine/list.h"
#include "wine/win4wine.h"

static void themed_caption_geometry(HWND hwnd, HTHEME theme, RECT *caption, RECT buttons[3]);
static BOOL themed_tool_window(DWORD exstyle);
BOOL WINAPI Win4WineDrawNonClient(HWND hwnd, HDC target);
static BOOL draw_non_client(HWND hwnd, HDC target, BOOL paint);
static BOOL themed_frame(HWND hwnd);

struct caption_region
{
    struct list entry;
    HWND hwnd;
    WNDPROC original;
    HRGN managed;
    BOOL updating, abandoned;
    BOOL replaced;      /* abandoned, and the application has had a region of its own */
    BOOL painting;      /* draw_non_client paints the whole frame once the region is set */
    int shape_part;     /* what managed was made for: the caption's part (0: make it anew), */
    RECT shape_caption; /* its rectangle and the window's size */
    SIZE shape_window;
};

/* The windows shaped here, kept in the process: the subclass looks its
 * window up for every message, and a window property would ask wineserver
 * each time. Only this process's windows are shaped. */
static struct list regions = LIST_INIT(regions);
static CRITICAL_SECTION regions_section;
static CRITICAL_SECTION_DEBUG regions_section_debug =
{
    0, 0, &regions_section,
    { &regions_section_debug.ProcessLocksList, &regions_section_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": regions_section") }
};
static CRITICAL_SECTION regions_section = { &regions_section_debug, -1, 0, 0, 0, 0 };

static struct caption_region *find_region(HWND hwnd)
{
    struct caption_region *region, *found = NULL;
    EnterCriticalSection(&regions_section);
    LIST_FOR_EACH_ENTRY(region, &regions, struct caption_region, entry)
        if (region->hwnd == hwnd) { found = region; break; }
    LeaveCriticalSection(&regions_section);
    return found;
}

static void add_region(struct caption_region *region)
{
    EnterCriticalSection(&regions_section);
    list_add_head(&regions, &region->entry);
    LeaveCriticalSection(&regions_section);
}

static void remove_region(struct caption_region *region)
{
    EnterCriticalSection(&regions_section);
    list_remove(&region->entry);
    LeaveCriticalSection(&regions_section);
}

/* A move keeps the window's size, so its region and caption pixels stay. */
static BOOL moved_only(UINT msg, LPARAM lparam)
{
    const WINDOWPOS *pos = (const WINDOWPOS *)lparam;
    return msg == WM_WINDOWPOSCHANGED && (pos->flags & SWP_NOSIZE) &&
           !(pos->flags & (SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_HIDEWINDOW));
}

/* A resize has had its WM_NCPAINT already (SetWindowPos erases before it
 * sends WM_WINDOWPOSCHANGED); only the region follows the new size, and the
 * part it uncovers is painted then. Painting it all again made every step
 * of a resize paint the frame twice. */
static BOOL resized_only(UINT msg, LPARAM lparam)
{
    const WINDOWPOS *pos = (const WINDOWPOS *)lparam;
    return msg == WM_WINDOWPOSCHANGED && !(pos->flags & (SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_HIDEWINDOW));
}

/* The part of a title bar that a ribbon draws: Windows 7's quick access
 * toolbar. UIRibbon.dll leaves an object in a property of its window, and
 * uxtheme asks it while it draws the frame (recorded on Windows 7 SP1 in
 * Paint); a ribbon that is never asked draws the toolbar in a band of its own
 * below the title bar. Coordinates are the window's. Part 0 is the toolbar
 * right of the icon; the ribbon implements no other. */
#ifdef _WIN64
struct ribbon_caption
{
    const struct ribbon_caption_vtbl
    {
        void *unknown0;
        HRESULT (WINAPI *layout)(struct ribbon_caption *, int part, void *unknown, const RECT *available, RECT *used,
                                 void *unknown2);
        BOOL (WINAPI *draw)(struct ribbon_caption *, int part, HDC hdc);
        HRESULT (WINAPI *hit_test)(struct ribbon_caption *, int part, POINT point, LONG *hit);
        HRESULT (WINAPI *mouse)(struct ribbon_caption *, int part, BOOL inside, UINT msg, WPARAM wparam, POINT point,
                                LPARAM unknown); /* 1: handled */
    } *vtbl;
};

static struct ribbon_caption *get_ribbon_caption(HWND hwnd)
{
    struct ribbon_caption *ribbon;
    HMODULE dll, module;

    if (win4wine_shell() != WIN4WINE_SHELL_WIN7 || !(dll = GetModuleHandleW(L"uiribbon.dll"))) return NULL;
    if (GetWindowThreadProcessId(hwnd, NULL) != GetCurrentThreadId()) return NULL;
    if (!(ribbon = GetPropW(hwnd, (const WCHAR *)0xa91c))) return NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (const WCHAR *)ribbon->vtbl, &module) || module != dll) return NULL;
    return ribbon;
}

static BOOL ribbon_caption_layout(HWND hwnd, const RECT *available, RECT *used)
{
    struct ribbon_caption *ribbon = get_ribbon_caption(hwnd);
    void *unknown[8] = {0};

    SetRectEmpty(used);
    return ribbon && ribbon->vtbl->layout(ribbon, 0, NULL, available, used, unknown) == S_OK && !IsRectEmpty(used);
}

static void ribbon_caption_draw(HWND hwnd, HDC hdc)
{
    struct ribbon_caption *ribbon = get_ribbon_caption(hwnd);
    if (ribbon) ribbon->vtbl->draw(ribbon, 0, hdc);
}

static LRESULT ribbon_caption_hit(HWND hwnd, POINT point)
{
    struct ribbon_caption *ribbon = get_ribbon_caption(hwnd);
    LONG hit = HTNOWHERE;

    if (!ribbon || ribbon->vtbl->hit_test(ribbon, 0, point, &hit) != S_OK) return HTNOWHERE;
    return hit;
}

static BOOL ribbon_caption_mouse(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, BOOL classic)
{
    struct ribbon_caption *ribbon;
    POINT point = {0, 0};
    RECT window;

    if (msg != WM_NCMOUSELEAVE && (msg < WM_NCMOUSEMOVE || msg > WM_NCMBUTTONDBLCLK)) return FALSE;
    if (!(ribbon = get_ribbon_caption(hwnd)) || (!classic && !themed_frame(hwnd))) return FALSE;
    GetWindowRect(hwnd, &window);
    if (msg != WM_NCMOUSELEAVE)
    {
        point.x = (short)LOWORD(lparam);
        point.y = (short)HIWORD(lparam);
    }
    point.x -= window.left;
    point.y -= window.top;
    if (msg == WM_NCMOUSEMOVE)
    {
        TRACKMOUSEEVENT track = {sizeof(track), TME_LEAVE | TME_NONCLIENT, hwnd};
        TrackMouseEvent(&track);
    }
    return ribbon->vtbl->mouse(ribbon, 0, msg != WM_NCMOUSELEAVE && wparam == HTBORDER, msg, wparam, point, 0) == 1;
}
#else
/* Not recorded in a 32-bit program */
static BOOL ribbon_caption_layout(HWND hwnd, const RECT *available, RECT *used) { return FALSE; }
static void ribbon_caption_draw(HWND hwnd, HDC hdc) { }
static LRESULT ribbon_caption_hit(HWND hwnd, POINT point) { return HTNOWHERE; }
static BOOL ribbon_caption_mouse(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, BOOL classic) { return FALSE; }
#endif

static const WCHAR ribbon_inactiveW[] = L"Win4WineRibbonInactive";

/* Paint sends itself WM_NCACTIVATE with FALSE while it is activated, and its title bar
 * stays active on Windows, so the state is that of WM_ACTIVATE. The bar also stays
 * active under a menu of the ribbon, as with a visual style (that case was not
 * looked at on Windows). */
static BOOL ribbon_classic_activate(HWND hwnd, BOOL active, HWND other)
{
    BOOL was = !GetPropW(hwnd, ribbon_inactiveW);

    if (!active && other && GetWindow(other, GW_OWNER) == hwnd && !(GetWindowLongW(other, GWL_STYLE) & WS_CAPTION))
        active = TRUE;
    if (active) RemovePropW(hwnd, ribbon_inactiveW);
    else SetPropW(hwnd, ribbon_inactiveW, (HANDLE)1);
    return was != active;
}

/* The classic title bar has been drawn: draw all of it but the buttons again, with
 * the toolbar. The rectangles are those of Windows 7. */
static void ribbon_classic_caption_draw(HWND hwnd, const WINDOWINFO *info)
{
    BOOL active = !GetPropW(hwnd, ribbon_inactiveW);
    NONCLIENTMETRICSW ncm = {sizeof(ncm)};
    int button = GetSystemMetrics(SM_CXSIZE) - 2;
    RECT bar, available, used, text;
    HDC window_dc, dc;
    HBITMAP bitmap;
    HFONT font = NULL;
    BOOL gradient = FALSE;
    WCHAR title[256];

    bar.left = info->cxWindowBorders;
    bar.top = info->cyWindowBorders;
    bar.right = info->rcWindow.right - info->rcWindow.left - bar.left;
    bar.bottom = bar.top + GetSystemMetrics(SM_CYCAPTION) - 1;
    SetRect(&available, bar.left + GetSystemMetrics(SM_CXSMICON) + 6, 0, bar.right - 3 * button - 6, bar.bottom + 1);
    if (IsRectEmpty(&available) || !ribbon_caption_layout(hwnd, &available, &used)) return;

    if (!(window_dc = GetWindowDC(hwnd))) return;
    dc = CreateCompatibleDC(window_dc);
    bitmap = CreateCompatibleBitmap(window_dc, bar.right, bar.bottom);
    if (dc && bitmap)
    {
        HGDIOBJ old_bitmap = SelectObject(dc, bitmap), old_font = NULL;

        SystemParametersInfoW(SPI_GETGRADIENTCAPTIONS, 0, &gradient, 0);
        DrawCaptionTempW(hwnd, dc, &bar, NULL, NULL, NULL, DC_ICON | (active ? DC_ACTIVE : 0) | (gradient ? DC_GRADIENT : 0));
        ribbon_caption_draw(hwnd, dc);
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0) &&
            (font = CreateFontIndirectW(&ncm.lfCaptionFont)))
            old_font = SelectObject(dc, font);
        if (!GetWindowTextW(hwnd, title, ARRAY_SIZE(title))) title[0] = 0;
        SetTextColor(dc, GetSysColor(active ? COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT));
        SetBkMode(dc, TRANSPARENT);
        SetRect(&text, used.right + 1, bar.top, available.right, bar.bottom);
        DrawTextW(dc, title, -1, &text, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
        ExcludeClipRect(window_dc, bar.right - 2 - button, bar.top + 2, bar.right - 2, bar.bottom - 2);
        ExcludeClipRect(window_dc, bar.right - 4 - 3 * button, bar.top + 2, bar.right - 4 - button, bar.bottom - 2);
        BitBlt(window_dc, bar.left, bar.top, bar.right - bar.left, bar.bottom - bar.top, dc, bar.left, bar.top, SRCCOPY);
        if (old_font) SelectObject(dc, old_font);
        SelectObject(dc, old_bitmap);
    }
    if (font) DeleteObject(font);
    if (bitmap) DeleteObject(bitmap);
    if (dc) DeleteDC(dc);
    ReleaseDC(hwnd, window_dc);
}

/***********************************************************************
 *      ClassicWndProc                                    (UXTHEME.85)
 *
 * UIRibbon.dll gives every message of its window to it while there is no
 * visual style. TRUE: the message is handled, with that result.
 */
BOOL WINAPI ClassicWndProc(void *object, HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, LRESULT *result)
{
    WINDOWINFO info = {sizeof(info)};
    POINT point;
    LRESULT hit;

    switch (msg)
    {
    case WM_NCPAINT:
    case WM_NCACTIVATE:
    case WM_SETTEXT:
    case WM_NCHITTEST:
    case WM_ACTIVATE:
        break;
    case WM_NCDESTROY:
        RemovePropW(hwnd, ribbon_inactiveW);
        return FALSE;
    default:
        if (!ribbon_caption_mouse(hwnd, msg, wparam, lparam, TRUE)) return FALSE;
        *result = 0;
        return TRUE;
    }

    if (win4wine_shell() != WIN4WINE_SHELL_WIN7 || IsThemeActive() || !GetWindowInfo(hwnd, &info) ||
        (info.dwStyle & (WS_CAPTION | WS_SYSMENU)) != (WS_CAPTION | WS_SYSMENU) || (info.dwExStyle & WS_EX_TOOLWINDOW))
        return FALSE;
    if (msg == WM_ACTIVATE)
    {
        if (ribbon_classic_activate(hwnd, LOWORD(wparam) != WA_INACTIVE, (HWND)lparam) &&
            !IsIconic(hwnd) && IsWindowVisible(hwnd))
            ribbon_classic_caption_draw(hwnd, &info);
        return FALSE;
    }
    *result = DefWindowProcW(hwnd, msg, wparam, lparam);
    if (msg == WM_NCHITTEST)
    {
        if (*result != HTCAPTION) return TRUE;
        point.x = (short)LOWORD(lparam) - info.rcWindow.left;
        point.y = (short)HIWORD(lparam) - info.rcWindow.top;
        if ((hit = ribbon_caption_hit(hwnd, point)) != HTNOWHERE) *result = hit;
    }
    else if (!IsIconic(hwnd) && IsWindowVisible(hwnd))
        ribbon_classic_caption_draw(hwnd, &info);
    return TRUE;
}

static LRESULT CALLBACK caption_region_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    struct caption_region *region = find_region(hwnd);
    WNDPROC original = region->original;
    LRESULT result;

    if (msg == WM_NCDESTROY)
    {
        if ((WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == caption_region_proc)
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)original);
        remove_region(region);
        if (region->managed) DeleteObject(region->managed);
        HeapFree(GetProcessHeap(), 0, region);
        return CallWindowProcW(original, hwnd, msg, wparam, lparam);
    }

    if (ribbon_caption_mouse(hwnd, msg, wparam, lparam, FALSE)) return 0;
    if (msg == WM_THEMECHANGED) region->shape_part = 0;
    result = CallWindowProcW(original, hwnd, msg, wparam, lparam);
    if ((msg == WM_WINDOWPOSCHANGED || msg == WM_STYLECHANGED || msg == WM_DPICHANGED ||
         msg == WM_THEMECHANGED) && find_region(hwnd) == region && !region->updating &&
        !moved_only(msg, lparam))
        draw_non_client(hwnd, NULL, !resized_only(msg, lparam));
    return result;
}

static void caption_region_made(struct caption_region *region, int part, const RECT *caption, const RECT *window)
{
    region->shape_part = part;
    region->shape_caption = *caption;
    region->shape_window.cx = window->right - window->left;
    region->shape_window.cy = window->bottom - window->top;
}

/* PAINT: the caller paints the whole frame afterwards. */
static void caption_region_update(HWND hwnd, HTHEME theme, const RECT *caption, BOOL maximized, BOOL paint)
{
    struct caption_region *region;
    HRGN current, shape = NULL, body = NULL, copy = NULL;
    RECT window;
    DWORD process;
    int kind, part;
    BOOL applied;

    GetWindowThreadProcessId(hwnd, &process);
    if (process != GetCurrentProcessId()) return;
    region = find_region(hwnd);
    if (region && region->updating) return;
    if (!theme && (!region || !region->managed)) return;
    if (!(current = CreateRectRgn(0, 0, 0, 0))) return;
    kind = GetWindowRgn(hwnd, current);

    if (region && region->abandoned)
    {
        /* Windows Media Player 9 has a region while it hides its title bar and
         * removes it to show the bar, whose corners are round again. */
        if (kind != ERROR) region->replaced = TRUE;
        if (kind != ERROR || !region->replaced) goto done;
        region->abandoned = region->replaced = FALSE;
    }

    /* An application region always wins, including one installed after ours. */
    if (region && region->managed && (kind == ERROR || !EqualRgn(current, region->managed)))
    {
        DeleteObject(region->managed);
        region->managed = NULL;
        region->abandoned = TRUE;
        region->replaced = kind != ERROR;
        goto done;
    }
    if (!region && kind != ERROR) goto done;

    if (!theme)
    {
        region->updating = TRUE;
        applied = SetWindowRgn(hwnd, NULL, FALSE);
        if (find_region(hwnd) != region) goto done;
        region->updating = FALSE;
        if (applied)
        {
            DeleteObject(region->managed);
            region->managed = NULL;
        }
        goto done;
    }

    GetWindowRect(hwnd, &window);
    /* A tool window's shape is its small caption's: Luna's has square corners
     * (on the reference XP machine). */
    if (themed_tool_window(GetWindowLongW(hwnd, GWL_EXSTYLE)))
        part = maximized ? WP_SMALLMAXCAPTION : WP_SMALLCAPTION;
    else
        part = maximized ? WP_MAXCAPTION : WP_CAPTION;
    /* A resize comes here for each WM_NCPAINT and for WM_WINDOWPOSCHANGED, and
     * the shape is made from the caption's image each time. */
    if (region && region->managed && region->shape_part == part && EqualRect(&region->shape_caption, caption) &&
        region->shape_window.cx == window.right - window.left &&
        region->shape_window.cy == window.bottom - window.top)
        goto done;
    if (FAILED(GetThemeBackgroundRegion(theme, NULL, part, CS_ACTIVE, caption, &shape))) goto done;
    body = CreateRectRgn(0, caption->bottom, window.right - window.left, window.bottom - window.top);
    if (!body || CombineRgn(shape, shape, body, RGN_OR) == ERROR) goto done;
    if (region && region->managed && EqualRgn(current, shape))
    {
        caption_region_made(region, part, caption, &window);
        goto done;
    }
    copy = CreateRectRgn(0, 0, 0, 0);
    if (!copy || CombineRgn(copy, shape, NULL, RGN_COPY) == ERROR) goto done;

    if (!region)
    {
        if (!(region = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*region)))) goto done;
        region->hwnd = hwnd;
        region->original = (WNDPROC)GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
        add_region(region);
        SetLastError(0);
        if (!SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)caption_region_proc) && GetLastError())
        {
            remove_region(region);
            HeapFree(GetProcessHeap(), 0, region);
            goto done;
        }
    }

    region->updating = TRUE;
    applied = SetWindowRgn(hwnd, shape, FALSE);
    if (applied) shape = NULL; /* The window now owns this handle. */
    if (find_region(hwnd) != region) goto done;
    region->updating = FALSE;
    if (applied)
    {
        if (region->managed) DeleteObject(region->managed);
        region->managed = copy;
        copy = NULL;
        caption_region_made(region, part, caption, &window);
        /* The previous region clipped any frame painting done before this
         * resize finished, and SetWindowRgn(..., FALSE) does not repaint.
         * Repaint the non-client part that the larger region now shows,
         * such as the right end of a menu bar after maximizing. */
        if (kind != ERROR && CombineRgn(current, region->managed, current, RGN_DIFF) > NULLREGION)
        {
            RECT client;
            POINT origin = {0, 0};
            HRGN area = CreateRectRgn(0, 0, 0, 0);
            GetClientRect(hwnd, &client);
            ClientToScreen(hwnd, &origin);
            if (area && CombineRgn(area, current, NULL, RGN_COPY) != ERROR)
            {
                OffsetRgn(area, window.left - origin.x, window.top - origin.y);
                /* The children too, in their next paint: one that painted before the
                 * region had grown painted nothing there, and counted as painted.
                 * Office's toolbars do so on WM_ACTIVATEAPP, which comes while the
                 * window is being restored and still has its minimized shape. */
                RedrawWindow(hwnd, NULL, area, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
                /* only the menu bar and the like: the caller paints the themed frame */
                region->painting = paint;
                RedrawWindow(hwnd, NULL, area, RDW_INVALIDATE | RDW_FRAME | RDW_NOCHILDREN | RDW_ERASENOW);
                if (find_region(hwnd) == region) region->painting = FALSE;
            }
            if (area) DeleteObject(area);
        }
    }

done:
    if (copy) DeleteObject(copy);
    if (body) DeleteObject(body);
    if (shape) DeleteObject(shape);
    DeleteObject(current);
}

/* Whether the caption is drawn active: as WM_NCACTIVATE last set it, as for
 * the classic caption (DefWindowProc's WM_ISACTIVEICON reports that state).
 * A window may look active without being the foreground window, such as a
 * native client's frame, whose client has the keyboard instead. */
static BOOL caption_active(HWND hwnd)
{
    return DefWindowProcW(hwnd, WM_ISACTIVEICON, 0, 0) != 0;
}

static int caption_button_state(HWND hwnd, HTHEME theme, int part, int state)
{
    int count;
    /* Luna supplies an inactive group after its four standard button images.
     * Leave themes with only the documented normal/hot/pressed/disabled group alone. */
    if (!caption_active(hwnd) &&
        SUCCEEDED(GetThemeInt(theme, part, state, TMT_IMAGECOUNT, &count)) && count >= 8)
        state += 4;
    return state;
}

static void uxtheme_draw_menu_button(HTHEME theme, HWND hwnd, HDC hdc, enum NONCLIENT_BUTTON_TYPE type,
                                     RECT rect, BOOL down, BOOL grayed)
{
    int part, state;

    switch (type)
    {
    case MENU_CLOSE_BUTTON:
        part = WP_MDICLOSEBUTTON;
        break;
    case MENU_MIN_BUTTON:
        part = WP_MDIMINBUTTON;
        break;
    case MENU_RESTORE_BUTTON:
        part = WP_MDIRESTOREBUTTON;
        break;
    case MENU_HELP_BUTTON:
        part = WP_MDIHELPBUTTON;
        break;
    /* There is no WP_MDIMAXBUTTON */
    default:
        user_api.pNonClientButtonDraw(hwnd, hdc, type, rect, down, grayed);
        return;
    }

    if (grayed)
        state = MINBS_DISABLED;
    else if (down)
        state = MINBS_PUSHED;
    else
        state = MINBS_NORMAL;

    if (IsThemeBackgroundPartiallyTransparent(theme, part, state))
        DrawThemeParentBackground(hwnd, hdc, &rect);
    DrawThemeBackground(theme, hdc, part, state, &rect, NULL);
}

/* The window of this process that keeps the classic frame and scroll bars
 * under a visual style: conhost's console in the XP shell. */
static HWND classic_frame;

void WINAPI Win4WineSetClassicFrame(HWND hwnd)
{
    classic_frame = hwnd;
}

BOOL has_classic_frame(HWND hwnd)
{
    return hwnd && hwnd == classic_frame;
}

/* Whether the visual style draws the window's frame */
static BOOL themed_frame(HWND hwnd)
{
    return !has_classic_frame(hwnd) && IsThemeActive();
}

void WINAPI UXTHEME_NonClientButtonDraw(HWND hwnd, HDC hdc, enum NONCLIENT_BUTTON_TYPE type,
                                        RECT rect, BOOL down, BOOL grayed)
{
    HTHEME theme;

    theme = has_classic_frame(hwnd) ? NULL : OpenThemeDataForDpi(NULL, L"Window", GetDpiForWindow(hwnd));
    if (!theme)
    {
        user_api.pNonClientButtonDraw(hwnd, hdc, type, rect, down, grayed);
        return;
    }

    switch (type)
    {
    case CAPTION_CLOSE_BUTTON:
    case CAPTION_MIN_BUTTON:
    case CAPTION_MAX_BUTTON:
    case CAPTION_RESTORE_BUTTON:
    {
        RECT caption, buttons[3];
        POINT cursor;
        int part, hit, expected, index, state;
        if (!win4wine_external_shell())
        {
            user_api.pNonClientButtonDraw(hwnd, hdc, type, rect, down, grayed);
            break;
        }
        themed_caption_geometry(hwnd, theme, &caption, buttons);
        if (type == CAPTION_CLOSE_BUTTON)
        {
            part = themed_tool_window(GetWindowLongW(hwnd, GWL_EXSTYLE)) ? WP_SMALLCLOSEBUTTON : WP_CLOSEBUTTON;
            expected = HTCLOSE; index = 0;
        }
        else if (type == CAPTION_MIN_BUTTON) { part = WP_MINBUTTON; expected = HTMINBUTTON; index = 2; }
        else
        {
            part = type == CAPTION_RESTORE_BUTTON || GetPropW(hwnd, L"Win4WineMaximized")
                ? WP_RESTOREBUTTON : WP_MAXBUTTON;
            expected = HTMAXBUTTON; index = 1;
        }
        GetCursorPos(&cursor);
        hit = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(cursor.x, cursor.y));
        state = grayed ? CBS_DISABLED : down ? CBS_PUSHED : hit == expected ? CBS_HOT : CBS_NORMAL;
        state = caption_button_state(hwnd, theme, part, state);
        DrawThemeBackground(theme, hdc, part, state, &buttons[index], NULL);
        break;
    }
    case MENU_CLOSE_BUTTON:
    case MENU_MIN_BUTTON:
    case MENU_MAX_BUTTON:
    case MENU_RESTORE_BUTTON:
    case MENU_HELP_BUTTON:
        uxtheme_draw_menu_button(theme, hwnd, hdc, type, rect, down, grayed);
        break;
    }

    CloseThemeData(theme);
}

/* XP's and Windows 7's styles draw tool windows too: the small caption and
 * frame parts, only the small close button, no icon, the small caption font
 * (Luna's on the reference XP machine). */
static BOOL themed_tool_window(DWORD exstyle)
{
    return (exstyle & WS_EX_TOOLWINDOW)
        && (MSSTYLES_ActiveThemeFormat4() || win4wine_shell() == WIN4WINE_SHELL_XP);
}

/* The frame around a captioned window: the sizing frame's, or the dialog
 * frame's without WS_THICKFRAME, except in Windows 7, which gives every
 * top-level captioned window of a program made for Windows Vista and later
 * (subsystem version 6 or more) the sizing frame's (as win32u does). Such a
 * program's SM_CXFRAME leaves out the padded border, as on Windows 7. */
static int frame_width(DWORD style, BOOL vertical)
{
    static int wide = -1;

    if (wide < 0) wide = win4wine_shell() == WIN4WINE_SHELL_WIN7 && HIWORD(GetProcessVersion(0)) >= 6;
    if ((style & WS_THICKFRAME) || wide)
        return GetSystemMetrics(vertical ? SM_CYFRAME : SM_CXFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
    return GetSystemMetrics(vertical ? SM_CYDLGFRAME : SM_CXDLGFRAME);
}

/* Caption button assets are independent of the classic SM_CXSIZE values.
 * Share their true geometry between painting and hit testing. */
static void themed_caption_geometry(HWND hwnd, HTHEME theme, RECT *caption, RECT buttons[3])
{
    RECT window;
    SIZE image;
    UINT dpi = GetDpiForWindow(hwnd);
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE);
    int border_x = frame_width(style, FALSE);
    /* XP keeps 2px between the buttons and to the frame at every DPI. */
    int gap = 2, padding = 2;
    int width = GetSystemMetrics(SM_CXSIZE), height = GetSystemMetrics(SM_CYSIZE) - 2;
    int i;
    GetWindowRect(hwnd, &window);
    OffsetRect(&window, -window.left, -window.top);
    *caption = window;
    caption->bottom = frame_width(style, TRUE)
        + GetSystemMetrics(SM_CYCAPTION) - 1;
    /* XP's caption is SM_CYCAPTION high also when the style's image is lower,
     * and its buttons are two pixels below the frame: Luna's 29 rows with
     * Large Fonts (SM_CYCAPTION 30) on the reference XP machine. */
    if (win4wine_shell() != WIN4WINE_SHELL_XP
        && SUCCEEDED(GetThemePartSize(theme, NULL, WP_CAPTION, CS_ACTIVE, NULL, TS_TRUE, &image)))
        caption->bottom = min(caption->bottom, MulDiv(image.cy, dpi, 96));
    /* The buttons are square, 4px less than SM_CYSIZE: the assets' 21x21 at
     * 96 DPI, 27x27 at 120 DPI (measured on XP). Windows 7's are 4px less
     * than SM_CXSIZE by SM_CYSIZE, which its visual style makes as wide as
     * the close button's image (31x17 for its 35x21; TITLEBARINFOEX and the
     * pixels on Windows 7 SP1). */
    if (SUCCEEDED(GetThemePartSize(theme, NULL, WP_CLOSEBUTTON, CBS_NORMAL, NULL, TS_TRUE, &image)))
    {
        width = height = GetSystemMetrics(SM_CYSIZE) - 4;
        if (MSSTYLES_ActiveThemeFormat4()) width = GetSystemMetrics(SM_CXSIZE) - 4;
    }
    /* Tool windows: the small caption, its button 4px less than SM_CXSMSIZE
     * by SM_CYSMSIZE (16x16 for 20x20, TITLEBARINFOEX on Windows 7 SP1; Luna's
     * 13x13 for 17x17 on the reference XP machine) */
    if (themed_tool_window(GetWindowLongW(hwnd, GWL_EXSTYLE)))
    {
        caption->bottom = frame_width(style, TRUE) + GetSystemMetrics(SM_CYSMCAPTION) - 1;
        width = GetSystemMetrics(SM_CXSMSIZE) - 4;
        height = GetSystemMetrics(SM_CYSMSIZE) - 4;
    }
    buttons[0].right = window.right - border_x - 2;
    buttons[0].left = buttons[0].right - width;
    buttons[0].bottom = caption->bottom - padding;
    buttons[0].top = buttons[0].bottom - height;
    for (i = 1; i < 3; i++)
    {
        buttons[i] = buttons[i - 1];
        OffsetRect(&buttons[i], -width - gap, 0);
    }
}

/* Whether the sizing template PART, drawn over RECT, covers POINT (-1 when
 * the style has none): XP's styles mark the caption's sizing border with it
 * (Luna's follows the caption's rounded corners). */
static int sizing_template_hit(HTHEME theme, int part, const RECT *rect, POINT point)
{
    BITMAPINFO info = {{sizeof(BITMAPINFOHEADER), 1, -1, 1, 32, BI_RGB}};
    HBITMAP bitmap;
    HGDIOBJ old;
    DWORD *bits;
    int hit = -1;
    HDC dc;

    if (!(dc = CreateCompatibleDC(NULL))) return -1;
    if ((bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, (void **)&bits, NULL, 0)))
    {
        old = SelectObject(dc, bitmap);
        *bits = 0;
        SetViewportOrgEx(dc, -point.x, -point.y, NULL);
        if (SUCCEEDED(DrawThemeBackground(theme, dc, part, CS_ACTIVE, rect, NULL)))
        {
            GdiFlush();
            hit = (*bits & 0xffffff) != 0;
        }
        SelectObject(dc, old);
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
    return hit;
}

/* The caption's buttons and system menu icon at POINT (window coordinates),
 * or HTNOWHERE. */
static LRESULT caption_button_hit(HWND hwnd, HTHEME theme, POINT point, LRESULT original, BOOL tool)
{
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE), exstyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
    RECT window, caption, buttons[3];
    int border_x = frame_width(style, FALSE), border_y = frame_width(style, TRUE), margin;

    if (!(style & WS_SYSMENU)) return HTNOWHERE;
    if (original == HTSYSMENU)
        return point.x >= border_x + GetSystemMetrics(SM_CXSMICON) + MulDiv(3, GetDpiForWindow(hwnd), 96)
            ? HTNOWHERE : HTSYSMENU;
    themed_caption_geometry(hwnd, theme, &caption, buttons);
    GetWindowRect(hwnd, &window);
    /* XP's public NC hit regions include caption padding around the images.
     * The close/max slots touch; the min/max slots retain their two-pixel gap. */
    margin = MulDiv(1, GetDpiForWindow(hwnd), 96);
    buttons[0].left -= margin;
    buttons[0].right = window.right - window.left - border_x;
    buttons[1].right = buttons[0].left;
    buttons[2].left -= margin;
    buttons[0].top = buttons[1].top = buttons[2].top = border_y;
    buttons[0].bottom = buttons[1].bottom = buttons[2].bottom = caption.bottom;
    if (point.y >= border_y + GetSystemMetrics(tool ? SM_CYSMCAPTION : SM_CYCAPTION)) return HTNOWHERE;
    /* A tool window has only the close button (XP's hit regions are the
     * same around Luna's small one). */
    if (PtInRect(&buttons[0], point)) return HTCLOSE;
    if (tool) return HTNOWHERE;
    if (!(style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) && (exstyle & WS_EX_CONTEXTHELP))
        return PtInRect(&buttons[1], point) ? HTHELP : HTNOWHERE;
    if (style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX))
    {
        if ((style & WS_MAXIMIZEBOX) && PtInRect(&buttons[1], point)) return HTMAXBUTTON;
        if ((style & WS_MINIMIZEBOX) && PtInRect(&buttons[2], point)) return HTMINBUTTON;
    }
    return HTNOWHERE;
}

/* The frame of a window with a visual style in the XP and Windows 7 shells,
 * as the reference machines hit test it at 96 DPI (any size or place).
 * In the caption, frame included, a sizable window sizes where XP's sizing
 * template covers the point (Windows 7: a tool window's; a captioned
 * window's everywhere outside the template's content margins), from the
 * corner within its left and right content margins and from the top within
 * the top margin, the edges counted in; everything else there is the
 * caption, also a fixed frame's. Below the caption, a sizable window's sides
 * have no corners, and the bottom's corners are 18 and 17 pixels wide. A
 * fixed frame's border there is its left three pixels and its right and
 * bottom two, XP's bottom corners also the row above, six and five pixels
 * wide; the rest is the client (Windows 7 keeps the frame as drawn above
 * the 92nd row, but in tool windows). */
static LRESULT themed_frame_hit(HWND hwnd, HTHEME theme, POINT point, LRESULT original, BOOL tool)
{
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE);
    UINT dpi = GetDpiForWindow(hwnd);
    int shell = win4wine_shell(), width, height, border_x, border_y, band, dialog;
    RECT window;

    GetWindowRect(hwnd, &window);
    width = window.right - window.left;
    height = window.bottom - window.top;
    border_x = frame_width(style, FALSE);
    border_y = frame_width(style, TRUE);
    band = border_y + GetSystemMetrics(tool ? SM_CYSMCAPTION : SM_CYCAPTION);
    if (point.y < band)
    {
        int part = tool ? WP_SMALLCAPTIONSIZINGTEMPLATE : WP_CAPTIONSIZINGTEMPLATE;
        RECT rect = {0, 0, width, band};
        MARGINS margins;
        BOOL left, right;
        int sizing;

        if (!(style & WS_THICKFRAME)) return HTCAPTION;
        if (FAILED(GetThemeMargins(theme, NULL, part, CS_ACTIVE, TMT_CONTENTMARGINS, NULL, &margins)))
            return original;
        left = point.x <= margins.cxLeftWidth;
        right = point.x >= width - margins.cxRightWidth;
        if (shell == WIN4WINE_SHELL_WIN7 && !tool)
            sizing = left || right || point.y <= margins.cyTopHeight;
        else
            sizing = sizing_template_hit(theme, part, &rect, point);
        if (sizing < 0) return original;
        if (!sizing) return HTCAPTION;
        if (point.y <= margins.cyTopHeight) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
        return left ? HTLEFT : right ? HTRIGHT : HTCAPTION;
    }
    if (style & WS_THICKFRAME)
    {
        if (point.y >= height - border_y)
            return point.x < MulDiv(18, dpi, 96) ? HTBOTTOMLEFT
                : point.x >= width - MulDiv(17, dpi, 96) ? HTBOTTOMRIGHT : HTBOTTOM;
        if (point.x < border_x) return HTLEFT;
        if (point.x >= width - border_x) return HTRIGHT;
        return original;
    }
    if (original != HTBORDER) return original;
    if (shell == WIN4WINE_SHELL_WIN7 && !tool && point.y < MulDiv(92, dpi, 96)) return HTBORDER;
    dialog = GetSystemMetrics(SM_CXDLGFRAME);
    if (point.x < dialog || point.x >= width - (dialog - 1) || point.y >= height - (dialog - 1)) return HTBORDER;
    if (shell == WIN4WINE_SHELL_XP && point.y >= height - dialog
        && (point.x < MulDiv(6, dpi, 96) || point.x >= width - MulDiv(5, dpi, 96))) return HTBORDER;
    return HTCLIENT;
}

LRESULT WINAPI Win4WineNcHitTest(HWND hwnd, LPARAM coordinates, LRESULT original)
{
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE), exstyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
    POINT point = {(short)LOWORD(coordinates), (short)HIWORD(coordinates)};
    RECT window;
    HTHEME theme;
    LRESULT hit;
    BOOL tool, frames;
    int border_x, border_y;

    if (!win4wine_external_shell() || !themed_frame(hwnd)
        || (style & WS_CAPTION) != WS_CAPTION
        || (style & WS_CHILD) || ((exstyle & WS_EX_TOOLWINDOW) && !themed_tool_window(exstyle))) return original;
    /* XP's and Windows 7's frames; a maximized window's is off the screen */
    frames = (win4wine_shell() == WIN4WINE_SHELL_XP || win4wine_shell() == WIN4WINE_SHELL_WIN7)
        && !IsZoomed(hwnd) && !IsIconic(hwnd) && !GetPropW(hwnd, L"Win4WineMaximized");
    if (!frames && !(style & WS_SYSMENU)) return original;
    tool = themed_tool_window(exstyle);
    GetWindowRect(hwnd, &window);
    point.x -= window.left; point.y -= window.top;
    if (point.x < 0 || point.y < 0 || point.x >= window.right - window.left || point.y >= window.bottom - window.top)
        return original;
    theme = OpenThemeDataForDpi(NULL, L"Window", GetDpiForWindow(hwnd));
    if (!theme) return original;
    hit = caption_button_hit(hwnd, theme, point, original, tool);
    if (hit == HTNOWHERE && frames) hit = themed_frame_hit(hwnd, theme, point, original, tool);
    CloseThemeData(theme);
    if (hit == HTNOWHERE || hit == HTCAPTION)
    {
        LRESULT ribbon = ribbon_caption_hit(hwnd, point);
        if (ribbon != HTNOWHERE) return ribbon;
    }
    if (hit != HTNOWHERE) return hit;
    /* Elsewhere the caption beside the buttons, and the classic frame */
    border_x = frame_width(style, FALSE);
    border_y = frame_width(style, TRUE);
    if (original != HTSYSMENU && point.x >= border_x && point.x < window.right - window.left - border_x
        && point.y >= border_y && point.y < border_y + GetSystemMetrics(tool ? SM_CYSMCAPTION : SM_CYCAPTION))
        return HTCAPTION;
    return original;
}

/* WM_GETTITLEBARINFOEX in the Windows 7 shell (measured on Windows 7 SP1;
 * XP has no such message).
 *
 * With a visual style: the title bar from the icon's right to the frame,
 * one pixel less high than the caption; each button's rectangle as drawn,
 * zeros for the title bar itself and the system menu; states of
 * STATE_SYSTEM_PRESSED for the buttons shown, STATE_SYSTEM_UNAVAILABLE for
 * a disabled one, STATE_SYSTEM_INVISIBLE for those not shown.
 *
 * The classic look: GetTitleBarInfo's title bar and states, and for each
 * button not invisible its place in the row of SM_CXSIZE by SM_CYSIZE
 * places from the frame (close, then maximize or help, then minimize; the
 * small sizes in a tool window, which keeps minimize and maximize), a pixel
 * larger on each side. */
BOOL WINAPI Win4WineTitleBarInfoEx(HWND hwnd, TITLEBARINFOEX *info)
{
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE), exstyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
    BOOL tool = (exstyle & WS_EX_TOOLWINDOW) != 0;
    RECT window, caption, buttons[3];
    HTHEME theme = NULL;
    int border_x, border_y, i;

    if (win4wine_shell() != WIN4WINE_SHELL_WIN7 || !info || info->cbSize != sizeof(*info)) return FALSE;
    memset(&info->rcTitleBar, 0, sizeof(*info) - FIELD_OFFSET(TITLEBARINFOEX, rcTitleBar));
    if (IsThemeActive() && !(style & WS_CHILD) && (style & WS_CAPTION) == WS_CAPTION)
        theme = OpenThemeDataForDpi(NULL, L"Window", GetDpiForWindow(hwnd));
    if (!theme)
    {
        TITLEBARINFO classic = {sizeof(classic)};
        int width = GetSystemMetrics(tool ? SM_CXSMSIZE : SM_CXSIZE);
        int height = GetSystemMetrics(tool ? SM_CYSMSIZE : SM_CYSIZE);
        static const int slots[] = {0, 0, 2, 1, 1, 0};

        if (!GetTitleBarInfo(hwnd, &classic)) return FALSE;
        info->rcTitleBar = classic.rcTitleBar;
        memcpy(info->rgstate, classic.rgstate, sizeof(classic.rgstate));
        for (i = 2; i <= CCHILDREN_TITLEBAR; i++)
        {
            if (info->rgstate[i] & STATE_SYSTEM_INVISIBLE) continue;
            SetRect(&info->rgrect[i], classic.rcTitleBar.right - (slots[i] + 1) * width, classic.rcTitleBar.top,
                    classic.rcTitleBar.right - slots[i] * width, classic.rcTitleBar.top + height);
            InflateRect(&info->rgrect[i], 1, 1);
        }
        return TRUE;
    }

    GetWindowRect(hwnd, &window);
    border_x = frame_width(style, FALSE);
    border_y = frame_width(style, TRUE);
    info->rcTitleBar.left = window.left + border_x;
    info->rcTitleBar.top = window.top + border_y;
    info->rcTitleBar.right = window.right - border_x;
    info->rcTitleBar.bottom = info->rcTitleBar.top + GetSystemMetrics(tool ? SM_CYSMCAPTION : SM_CYCAPTION) - 1;
    if ((style & WS_SYSMENU) && !tool) info->rcTitleBar.left += GetSystemMetrics(SM_CXSMICON);
    for (i = 1; i <= CCHILDREN_TITLEBAR; i++) info->rgstate[i] = STATE_SYSTEM_INVISIBLE;
    if (!(style & WS_SYSMENU))
    {
        CloseThemeData(theme);
        return TRUE;
    }
    themed_caption_geometry(hwnd, theme, &caption, buttons);
    CloseThemeData(theme);
    for (i = 0; i < 3; i++) OffsetRect(&buttons[i], window.left, window.top);

    info->rgrect[5] = buttons[0];
    info->rgstate[5] = (GetClassLongW(hwnd, GCL_STYLE) & CS_NOCLOSE) ? STATE_SYSTEM_UNAVAILABLE : STATE_SYSTEM_PRESSED;
    if (tool) return TRUE;
    if (style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX))
    {
        info->rgrect[3] = buttons[1];
        info->rgrect[2] = buttons[2];
        info->rgstate[3] = (style & WS_MAXIMIZEBOX) ? STATE_SYSTEM_PRESSED : STATE_SYSTEM_UNAVAILABLE;
        info->rgstate[2] = (style & WS_MINIMIZEBOX) ? STATE_SYSTEM_PRESSED : STATE_SYSTEM_UNAVAILABLE;
    }
    else if (exstyle & WS_EX_CONTEXTHELP)
    {
        info->rgrect[4] = buttons[1];
        info->rgstate[4] = STATE_SYSTEM_PRESSED;
    }
    return TRUE;
}

/* Render the user's active Window theme while retaining user32's non-client
 * geometry and hit testing. This is only enabled for the external XP shell. */
BOOL WINAPI Win4WineDrawNonClient(HWND hwnd, HDC target)
{
    return draw_non_client(hwnd, target, TRUE);
}

/* The band at the top of the window, in window coordinates, that
 * Win4WineDrawNonClient covers with the caption image; FALSE when it would
 * draw no caption. user32 leaves the band out of the classic WM_NCPAINT,
 * whose caption and buttons were painted only to be painted over. */
BOOL WINAPI Win4WineCaptionBand(HWND hwnd, RECT *band)
{
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE), exstyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
    RECT window, client, buttons[3];
    POINT origin = {0, 0};
    HTHEME theme;
    int border_y;

    if (!win4wine_external_shell() || (style & WS_CAPTION) != WS_CAPTION || (style & WS_CHILD) ||
        !themed_frame(hwnd) || ((exstyle & WS_EX_TOOLWINDOW) && !themed_tool_window(exstyle)))
        return FALSE;
    if (!(theme = OpenThemeDataForDpi(NULL, L"Window", GetDpiForWindow(hwnd)))) return FALSE;
    GetWindowRect(hwnd, &window);
    GetClientRect(hwnd, &client);
    ClientToScreen(hwnd, &origin);
    OffsetRect(&client, origin.x - window.left, origin.y - window.top);
    border_y = frame_width(style, TRUE);
    themed_caption_geometry(hwnd, theme, band, buttons);
    /* As draw_non_client stretches the caption image. */
    band->bottom = max(band->bottom, min(border_y + GetSystemMetrics(themed_tool_window(exstyle) ? SM_CYSMCAPTION
                                                                                               : SM_CYCAPTION),
                                         client.top));
    CloseThemeData(theme);
    return TRUE;
}

/* Without PAINT, only the window's region follows its caption (TARGET NULL). */
static BOOL draw_non_client(HWND hwnd, HDC target, BOOL paint)
{
    struct caption_region *region;
    HTHEME theme;
    HDC dc;
    DWORD style = GetWindowLongW(hwnd, GWL_STYLE), exstyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
    RECT window, client, caption, background, part, text, buttons[3];
    POINT origin;
    BOOL active, maximized, caption_visible, tool;
    int saved, border_x, border_y, caption_height, state;
    LOGFONTW lf;
    HFONT font = NULL;
    WCHAR title[512];
    HICON icon;
    DWORD options;

    if (!win4wine_external_shell()
        || (style & WS_CAPTION) != WS_CAPTION || (style & WS_CHILD)
        || ((exstyle & WS_EX_TOOLWINDOW) && (!IsThemeActive() || !themed_tool_window(exstyle))))
    {
        if (!target) caption_region_update(hwnd, NULL, NULL, FALSE, FALSE);
        return FALSE;
    }
    tool = themed_tool_window(exstyle);
    if (!themed_frame(hwnd))
    {
        UINT flags = DFCS_CAPTIONRESTORE;
        POINT cursor;
        int hit;
        if (!target) caption_region_update(hwnd, NULL, NULL, FALSE, FALSE);
        if (!paint || !GetPropW(hwnd, L"Win4WineMaximized") || !(style & WS_MAXIMIZEBOX)) return FALSE;
        dc = target ? target : GetWindowDC(hwnd);
        if (!dc) return FALSE;
        saved = SaveDC(dc);
        GetWindowRect(hwnd, &part);
        OffsetRect(&part, -part.left, -part.top);
        border_x = frame_width(style, FALSE);
        border_y = frame_width(style, TRUE);
        part.right -= border_x + GetSystemMetrics(SM_CXSIZE);
        part.left = part.right - GetSystemMetrics(SM_CXSIZE);
        part.top = border_y + 2;
        part.bottom = border_y + GetSystemMetrics(SM_CYSIZE) - 2;
        part.right -= 2;
        GetCursorPos(&cursor);
        hit = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(cursor.x, cursor.y));
        if (hit == HTMAXBUTTON && GetKeyState(VK_LBUTTON) < 0) flags |= DFCS_PUSHED;
        DrawFrameControl(dc, &part, DFC_CAPTION, flags);
        if (saved) RestoreDC(dc, saved);
        if (!target) ReleaseDC(hwnd, dc);
        return TRUE;
    }
    if (paint && (region = find_region(hwnd)) && region->painting) return TRUE;
    theme = OpenThemeDataForDpi(NULL, L"Window", GetDpiForWindow(hwnd));
    if (!theme) return FALSE;
    GetWindowRect(hwnd, &window);
    GetClientRect(hwnd, &client);
    origin.x = origin.y = 0;
    ClientToScreen(hwnd, &origin);
    OffsetRect(&client, origin.x - window.left, origin.y - window.top);
    OffsetRect(&window, -window.left, -window.top);
    active = caption_active(hwnd);
    maximized = IsZoomed(hwnd) || !!GetPropW(hwnd, L"Win4WineMaximized");
    state = active ? CS_ACTIVE : CS_INACTIVE;
    border_x = frame_width(style, FALSE);
    border_y = frame_width(style, TRUE);
    caption_height = GetSystemMetrics(tool ? SM_CYSMCAPTION : SM_CYCAPTION) - 1;
    themed_caption_geometry(hwnd, theme, &caption, buttons);
    /* The buttons and title are placed against the raw caption height, but XP
     * stretches the caption image over the whole SM_CYCAPTION, including the
     * row that would otherwise stay in the window colour above the client. */
    caption.bottom = max(caption.bottom, min(border_y + caption_height + 1, client.top));
    /* XP draws a maximized window's caption inside its frame, which is off
     * the screen, so the image's edges are the screen's (Luna's Blue and
     * Silver on the reference XP machine). */
    background = caption;
    if (maximized && win4wine_shell() == WIN4WINE_SHELL_XP)
    {
        background.top = border_y;
        background.left = border_x;
        background.right = window.right - border_x;
    }
    if (!target) caption_region_update(hwnd, theme, &background, maximized, paint);
    if (!paint)
    {
        CloseThemeData(theme);
        return TRUE;
    }
    dc = target ? target : GetWindowDC(hwnd);
    if (!dc) { CloseThemeData(theme); return FALSE; }
    saved = SaveDC(dc);
    if (!saved)
    {
        if (!target) ReleaseDC(hwnd, dc);
        CloseThemeData(theme);
        return FALSE;
    }
    ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
    /* A target clipped to the borders skips the caption, the costly part. */
    caption_visible = RectVisible(dc, &caption);
    if (caption_visible)
        DrawThemeBackground(theme, dc, tool ? (maximized ? WP_SMALLMAXCAPTION : WP_SMALLCAPTION)
                            : maximized ? WP_MAXCAPTION : WP_CAPTION, state, &background, NULL);
    part = window; part.top = caption.bottom; part.right = border_x;
    if (RectVisible(dc, &part))
        DrawThemeBackground(theme, dc, tool ? WP_SMALLFRAMELEFT : WP_FRAMELEFT, active ? FS_ACTIVE : FS_INACTIVE, &part,
                            NULL);
    part = window; part.top = caption.bottom; part.left = window.right - border_x;
    if (RectVisible(dc, &part))
        DrawThemeBackground(theme, dc, tool ? WP_SMALLFRAMERIGHT : WP_FRAMERIGHT, active ? FS_ACTIVE : FS_INACTIVE, &part,
                            NULL);
    part = window; part.top = window.bottom - border_y;
    if (RectVisible(dc, &part))
        DrawThemeBackground(theme, dc, tool ? WP_SMALLFRAMEBOTTOM : WP_FRAMEBOTTOM, active ? FS_ACTIVE : FS_INACTIVE, &part,
                            NULL);
    if (!caption_visible) goto done;

    text = caption;
    text.top = border_y;
    text.left += border_x + 2;
    text.right -= border_x + 2;
    options = (DWORD)(DWORD_PTR)GetPropW(hwnd, L"Win4WineNonClientOptions");
    /* Small icons first, as the classic caption: the window's own or the one
     * made from its big icon's 16x16 image, then the class's. */
    icon = (HICON)SendMessageW(hwnd, WM_GETICON, ICON_SMALL2, 0);
    if (!icon) icon = (HICON)GetClassLongPtrW(hwnd, GCLP_HICONSM);
    if (!icon) icon = (HICON)SendMessageW(hwnd, WM_GETICON, ICON_BIG, 0);
    if (!icon) icon = (HICON)GetClassLongPtrW(hwnd, GCLP_HICON);
    /* Match the classic caption's default icon, without adding one to modal dialogs. */
    if (!icon && !(exstyle & WS_EX_DLGMODALFRAME))
        icon = LoadImageW(NULL, (LPCWSTR)IDI_WINLOGO, IMAGE_ICON,
                         GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                         LR_DEFAULTCOLOR | LR_SHARED);
    /* SetWindowThemeAttribute: Windows 7's folder windows draw neither */
    if ((options & WTNCA_NODRAWICON) || tool) icon = NULL;
    if (icon && (style & WS_SYSMENU))
    {
        int width = GetSystemMetrics(SM_CXSMICON), height = GetSystemMetrics(SM_CYSMICON);
        DrawIconEx(dc, text.left, text.top + (caption_height - height) / 2,
                   icon, width, height, 0, NULL, DI_NORMAL);
        text.left += width + 4;
    }
    /* XP and Windows 7 start the title two pixels further in without an icon
     * (a message box's on the reference XP machine, a popup's with a caption
     * on Windows 7); tool windows' at the frame on XP, a pixel past it on
     * Windows 7 */
    else if (tool)
        text.left -= win4wine_shell() == WIN4WINE_SHELL_XP ? 2 : 1;
    else if (win4wine_shell() == WIN4WINE_SHELL_XP || win4wine_shell() == WIN4WINE_SHELL_WIN7)
        text.left += 2;
    /* A maximized window's title moves by the difference between the two
     * parts' caption margins (Luna Silver's 10 and 4: six pixels further in
     * on the reference XP machine) */
    if (maximized && win4wine_shell() == WIN4WINE_SHELL_XP)
    {
        MARGINS max_margins, margins;
        if (SUCCEEDED(GetThemeMargins(theme, dc, WP_MAXCAPTION, state, TMT_CAPTIONMARGINS, NULL, &max_margins))
            && SUCCEEDED(GetThemeMargins(theme, dc, WP_CAPTION, state, TMT_CAPTIONMARGINS, NULL, &margins)))
            text.left += max_margins.cxLeftWidth - margins.cxLeftWidth;
    }
    if (style & WS_SYSMENU)
    {
        POINT cursor;
        int hit = HTNOWHERE, button_state;
        HMENU menu = GetSystemMenu(hwnd, FALSE);
        UINT close_state = GetMenuState(menu, SC_CLOSE, MF_BYCOMMAND);
        GetCursorPos(&cursor);
        if (cursor.x >= 0 && cursor.y >= 0)
            hit = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(cursor.x, cursor.y));
        part = buttons[0];
        button_state = (close_state == (UINT)-1 || (close_state & (MF_DISABLED | MF_GRAYED)))
            ? CBS_DISABLED : hit == HTCLOSE ? (GetKeyState(VK_LBUTTON) < 0 ? CBS_PUSHED : CBS_HOT) : CBS_NORMAL;
        button_state = caption_button_state(hwnd, theme, tool ? WP_SMALLCLOSEBUTTON : WP_CLOSEBUTTON, button_state);
        DrawThemeBackground(theme, dc, tool ? WP_SMALLCLOSEBUTTON : WP_CLOSEBUTTON, button_state, &part, NULL);
        text.right = part.left - 2;
        if (tool) ;
        else if (style & (WS_MINIMIZEBOX | WS_MAXIMIZEBOX))
        {
            part = buttons[1];
            button_state = !(style & WS_MAXIMIZEBOX) ? MAXBS_DISABLED
                : hit == HTMAXBUTTON ? (GetKeyState(VK_LBUTTON) < 0 ? MAXBS_PUSHED : MAXBS_HOT) : MAXBS_NORMAL;
            button_state = caption_button_state(hwnd, theme, maximized ? WP_RESTOREBUTTON : WP_MAXBUTTON, button_state);
            DrawThemeBackground(theme, dc, maximized ? WP_RESTOREBUTTON : WP_MAXBUTTON, button_state, &part, NULL);
            part = buttons[2];
            button_state = !(style & WS_MINIMIZEBOX) ? MINBS_DISABLED
                : hit == HTMINBUTTON ? (GetKeyState(VK_LBUTTON) < 0 ? MINBS_PUSHED : MINBS_HOT) : MINBS_NORMAL;
            button_state = caption_button_state(hwnd, theme, WP_MINBUTTON, button_state);
            DrawThemeBackground(theme, dc, WP_MINBUTTON, button_state, &part, NULL);
            text.right = part.left - 2;
        }
        else if (exstyle & WS_EX_CONTEXTHELP)
        {
            /* XP puts the help button in the maximize button's place. */
            part = buttons[1];
            button_state = hit == HTHELP ? (GetKeyState(VK_LBUTTON) < 0 ? HBS_PUSHED : HBS_HOT) : HBS_NORMAL;
            button_state = caption_button_state(hwnd, theme, WP_HELPBUTTON, button_state);
            DrawThemeBackground(theme, dc, WP_HELPBUTTON, button_state, &part, NULL);
            text.right = part.left - 2;
        }
    }
    if (icon && !tool)
    {
        RECT available, used;

        SetRect(&available, text.left - 1, 0, text.right - 1, caption.bottom);
        if (ribbon_caption_layout(hwnd, &available, &used))
        {
            ribbon_caption_draw(hwnd, dc);
            text.left = used.right;
        }
    }
    /* The caption font of SPI_GETNONCLIENTMETRICS, which applying the theme
     * set: above 96 DPI the theme's point size converted again would be a
     * pixel larger than XP's (10pt is 17 pixels at 120 DPI, XP's caption 16). */
    {
        NONCLIENTMETRICSW ncm = {sizeof(ncm)};
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
            font = CreateFontIndirectW(tool ? &ncm.lfSmCaptionFont : &ncm.lfCaptionFont);
        else if (SUCCEEDED(GetThemeSysFont(theme, TMT_CAPTIONFONT, &lf)))
            font = CreateFontIndirectW(&lf);
    }
    if (font) SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    title[0] = 0;
    if (!(options & WTNCA_NODRAWCAPTION)) GetWindowTextW(hwnd, title, ARRAY_SIZE(title));
    SetTextColor(dc, GetThemeSysColor(theme, active ? COLOR_CAPTIONTEXT : COLOR_INACTIVECAPTIONTEXT));
    text.bottom = text.top + caption_height + 1;
    DrawThemeText(theme, dc, tool ? WP_SMALLCAPTION : maximized ? WP_MAXCAPTION : WP_CAPTION, state, title, -1,
                  DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS, 0, &text);
done:
    RestoreDC(dc, saved);
    if (font) DeleteObject(font);
    if (!target) ReleaseDC(hwnd, dc);
    CloseThemeData(theme);
    return TRUE;
}
