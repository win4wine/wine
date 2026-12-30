/*
 * Copyright 2025 Louis Lenders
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

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(magnification);

/* The magnifier control (Magnification API, Windows 7 and later):
 * a child window of the class "Magnifier" shows the screen's source
 * rectangle scaled by its transform. Windows composes it in win32k (or
 * the DWM); here it reads the screen through a screen DC and stretches
 * it, again on every MagSetWindowSource and on a timer, so a picture that
 * changes under a still pointer changes in the magnifier too. */

typedef struct tagMAGTRANSFORM
{
    float v[3][3];
} MAGTRANSFORM, *PMAGTRANSFORM;

#define MS_SHOWMAGNIFIEDCURSOR 0x0001
#define MS_CLIPAROUNDCURSOR    0x0002
#define MS_INVERTCOLORS        0x0004

#define REFRESH_TIMER 1
#define REFRESH_MS    30

static const WCHAR magnifier_class[] = L"Magnifier";

struct magnifier
{
    RECT source;
    MAGTRANSFORM transform;
};

static HINSTANCE instance;
static LONG initialized;

static struct magnifier *get_magnifier(HWND hwnd)
{
    WCHAR name[ARRAY_SIZE(magnifier_class) + 1];

    if (!GetClassNameW(hwnd, name, ARRAY_SIZE(name)) || wcsicmp(name, magnifier_class)) return NULL;
    return (struct magnifier *)GetWindowLongPtrW(hwnd, 0);
}

/* The source with the magnifier's own top-level window left out: a
 * window docked across a whole edge of the screen (Magnify's docked
 * mode) moves the source off it, so the magnifier never shows itself.
 * Windows leaves the magnifier out of what it composes; a screen DC
 * holds it, so the part of the screen beneath it cannot be shown. */
static RECT visible_source(HWND hwnd, const RECT *source)
{
    RECT own, screen, overlap, result = *source;
    HWND root = GetAncestor(hwnd, GA_ROOT);

    if (!root || root == hwnd || !GetWindowRect(root, &own)) return result;
    if (!IntersectRect(&overlap, &own, source)) return result;
    screen.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    screen.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    screen.right = screen.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    screen.bottom = screen.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);

    if (own.left <= screen.left && own.right >= screen.right)
    {
        if (own.top <= screen.top) OffsetRect(&result, 0, own.bottom - result.top);
        else if (own.bottom >= screen.bottom) OffsetRect(&result, 0, own.top - result.bottom);
    }
    else if (own.top <= screen.top && own.bottom >= screen.bottom)
    {
        if (own.left <= screen.left) OffsetRect(&result, own.right - result.left, 0);
        else if (own.right >= screen.right) OffsetRect(&result, own.left - result.right, 0);
    }
    return result;
}

static void draw_cursor(HDC hdc, const RECT *source, float scale_x, float scale_y)
{
    CURSORINFO info = {sizeof(info)};
    ICONINFO icon;
    BITMAP bitmap;
    int width, height;

    if (!GetCursorInfo(&info) || !(info.flags & CURSOR_SHOWING) || !info.hCursor) return;
    if (!GetIconInfo(info.hCursor, &icon)) return;
    GetObjectW(icon.hbmMask, sizeof(bitmap), &bitmap);
    width = bitmap.bmWidth;
    height = icon.hbmColor ? bitmap.bmHeight : bitmap.bmHeight / 2;
    DrawIconEx(hdc, (int)((info.ptScreenPos.x - (int)icon.xHotspot - source->left) * scale_x),
               (int)((info.ptScreenPos.y - (int)icon.yHotspot - source->top) * scale_y),
               info.hCursor, (int)(width * scale_x), (int)(height * scale_y), 0, NULL, DI_NORMAL);
    DeleteObject(icon.hbmMask);
    if (icon.hbmColor) DeleteObject(icon.hbmColor);
}

static void paint(HWND hwnd, HDC hdc)
{
    struct magnifier *mag = get_magnifier(hwnd);
    float scale_x, scale_y;
    HBITMAP bitmap, old;
    RECT client, source;
    HDC screen, memory;
    LONG style;

    GetClientRect(hwnd, &client);
    if (!mag || IsRectEmpty(&client)) return;
    scale_x = mag->transform.v[0][0] > 0 ? mag->transform.v[0][0] : 1;
    scale_y = mag->transform.v[1][1] > 0 ? mag->transform.v[1][1] : 1;
    source = visible_source(hwnd, &mag->source);
    style = GetWindowLongW(hwnd, GWL_STYLE);

    memory = CreateCompatibleDC(hdc);
    bitmap = CreateCompatibleBitmap(hdc, client.right, client.bottom);
    old = SelectObject(memory, bitmap);
    FillRect(memory, &client, GetStockObject(BLACK_BRUSH));
    if (!IsRectEmpty(&source) && (screen = GetDC(0)))
    {
        SetStretchBltMode(memory, COLORONCOLOR);
        StretchBlt(memory, 0, 0, (int)((source.right - source.left) * scale_x),
                   (int)((source.bottom - source.top) * scale_y), screen, source.left, source.top,
                   source.right - source.left, source.bottom - source.top, SRCCOPY);
        ReleaseDC(0, screen);
    }
    if (style & MS_SHOWMAGNIFIEDCURSOR) draw_cursor(memory, &source, scale_x, scale_y);
    BitBlt(hdc, 0, 0, client.right, client.bottom, memory, 0, 0,
           (style & MS_INVERTCOLORS) ? NOTSRCCOPY : SRCCOPY);
    SelectObject(memory, old);
    DeleteObject(bitmap);
    DeleteDC(memory);
}

static LRESULT WINAPI magnifier_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    struct magnifier *mag;
    PAINTSTRUCT ps;
    HDC hdc;

    switch (msg)
    {
    case WM_NCCREATE:
        if (!(mag = calloc(1, sizeof(*mag)))) return FALSE;
        mag->transform.v[0][0] = mag->transform.v[1][1] = mag->transform.v[2][2] = 1;
        SetWindowLongPtrW(hwnd, 0, (LONG_PTR)mag);
        break;
    case WM_CREATE:
        SetTimer(hwnd, REFRESH_TIMER, REFRESH_MS, NULL);
        return 0;
    case WM_TIMER:
        if (wparam == REFRESH_TIMER && IsWindowVisible(hwnd)) InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        hdc = BeginPaint(hwnd, &ps);
        paint(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    case WM_NCDESTROY:
        KillTimer(hwnd, REFRESH_TIMER);
        free(get_magnifier(hwnd));
        SetWindowLongPtrW(hwnd, 0, 0);
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

/* Windows 7's Magnify.exe magnifies only inside a job: started outside
 * one on the user's desktop, it sets AccessibilityTemp\magnifierpane to 3,
 * presses Win+U for winlogon's Ease of Access (utilman), which starts it
 * again through the accessibility broker in a job, and exits. Wine has no
 * such broker: Magnify.exe is put in a job of its own here, before its
 * main runs. */
static void magnify_in_job(void)
{
    WCHAR path[MAX_PATH], *name;
    BOOL in_job = FALSE;
    HANDLE job;

    if (!GetModuleFileNameW(NULL, path, ARRAY_SIZE(path))) return;
    name = wcsrchr(path, '\\');
    name = name ? name + 1 : path;
    if (wcsicmp(name, L"magnify.exe")) return;
    if (IsProcessInJob(GetCurrentProcess(), NULL, &in_job) && in_job) return;
    if (!(job = CreateJobObjectW(NULL, NULL))) return;
    /* The handle stays open: the job lives as long as the process. */
    if (!AssignProcessToJobObject(job, GetCurrentProcess()))
    {
        WARN("could not put Magnify in a job: %lu\n", GetLastError());
        CloseHandle(job);
    }
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, void *reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        instance = hinst;
        DisableThreadLibraryCalls(hinst);
        magnify_in_job();
    }
    return TRUE;
}

BOOL WINAPI MagInitialize(void)
{
    WNDCLASSW cls = {0};

    TRACE("\n");
    if (InterlockedIncrement(&initialized) > 1) return TRUE;
    cls.style = CS_GLOBALCLASS | CS_HREDRAW | CS_VREDRAW;
    cls.lpfnWndProc = magnifier_proc;
    cls.cbWndExtra = sizeof(struct magnifier *);
    cls.hInstance = instance;
    cls.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    cls.lpszClassName = magnifier_class;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    {
        InterlockedDecrement(&initialized);
        return FALSE;
    }
    return TRUE;
}

BOOL WINAPI MagUninitialize(void)
{
    TRACE("\n");
    if (initialized > 0 && !InterlockedDecrement(&initialized))
        UnregisterClassW(magnifier_class, instance);
    return TRUE;
}

BOOL WINAPI MagSetWindowSource(HWND hwnd, RECT rect)
{
    struct magnifier *mag = get_magnifier(hwnd);

    TRACE("%p %s\n", hwnd, wine_dbgstr_rect(&rect));
    if (!mag) return FALSE;
    mag->source = rect;
    InvalidateRect(hwnd, NULL, FALSE);
    return TRUE;
}

BOOL WINAPI MagGetWindowSource(HWND hwnd, RECT *rect)
{
    struct magnifier *mag = get_magnifier(hwnd);

    if (!mag || !rect) return FALSE;
    *rect = mag->source;
    return TRUE;
}

BOOL WINAPI MagSetWindowTransform(HWND hwnd, MAGTRANSFORM *transform)
{
    struct magnifier *mag = get_magnifier(hwnd);

    TRACE("%p %p\n", hwnd, transform);
    if (!mag || !transform) return FALSE;
    TRACE("scale %f %f\n", transform->v[0][0], transform->v[1][1]);
    mag->transform = *transform;
    InvalidateRect(hwnd, NULL, FALSE);
    return TRUE;
}

BOOL WINAPI MagGetWindowTransform(HWND hwnd, MAGTRANSFORM *transform)
{
    struct magnifier *mag = get_magnifier(hwnd);

    if (!mag || !transform) return FALSE;
    *transform = mag->transform;
    return TRUE;
}
