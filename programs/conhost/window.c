/*
 * Copyright 2001 Eric Pouech
 * Copyright 2020 Jacek Caban for CodeWeavers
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

#include "conhost.h"

#include <commctrl.h>
#include <winreg.h>
#include <shlobj.h>
#include <shlwapi.h>

#include "wine/debug.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(console);

#define WM_UPDATE_CONFIG  (WM_USER + 1)

enum update_state
{
    UPDATE_NONE,
    UPDATE_PENDING,
    UPDATE_BUSY
};

struct console_window
{
    HDC               mem_dc;          /* memory DC holding the bitmap below */
    HBITMAP           bitmap;          /* bitmap of display window content */
    HFONT             font;            /* font used for rendering, usually fixed */
    HMENU             popup_menu;      /* popup menu triggered by right mouse click */
    HBITMAP           cursor_bitmap;   /* bitmap used for the caret */
    BOOL              in_selection;    /* an area is being selected */
    COORD             selection_start; /* selection coordinates */
    COORD             selection_end;
    BOOL              marking;         /* the area is selected with Edit > Mark */
    BOOL              scrolling;       /* the keys scroll: Edit > Scroll */
    unsigned int      title_states;    /* what the window's title tells of these */
    HWND              find_dialog;     /* Edit > Find */
    HWND              properties;      /* Windows' property sheet (open_properties) */
    HANDLE            properties_process;
    BOOL              properties_defaults;
    FILETIME          properties_written; /* when the settings were last written, before */
    WCHAR            *original_title;  /* the title that the console started with */
    WCHAR            *link;            /* the shortcut that the console was opened with */
    WCHAR            *sheet_key;       /* the property sheet's name for config_key */
    unsigned int      history_buffers; /* these three are for the property sheet */
    BOOL              fixed_pos;       /* the window opens at WindowPosition */
    unsigned int      ui_charset;      /* default UI charset */
    WCHAR            *config_key;      /* config registry key name */
    LONG              ext_leading;     /* external leading for font */
    LONG              pad_top;         /* empty rows above and below the font in a cell (wide_cells) */
    LONG              pad_bottom;

    BOOL              quick_edit;      /* whether mouse ops are sent to app or used for content selection */
    unsigned int      menu_mask;       /* MK_CONTROL MK_SHIFT mask to drive submenu opening */
    COORD             win_pos;         /* position (in cells) of visible part of screen buffer in window */
    unsigned int      win_width;       /* size (in cells) of visible part of window (width & height) */
    unsigned int      win_height;
    unsigned int      cursor_size;     /* in % of cell height */
    int               cursor_visible;  /* cursor visibility */
    unsigned int      sb_width;        /* active screen buffer width */
    unsigned int      sb_height;       /* active screen buffer height */
    COORD             cursor_pos;      /* cursor position */
    unsigned int      close_on_exit;   /* whether conhost closes when all children have terminated */

    RECT              update;          /* screen buffer update rect */
    enum update_state update_state;    /* update state */
};

struct console_config
{
    DWORD         color_map[16];  /* console color table */
    unsigned int  cell_width;     /* width in pixels of a character */
    unsigned int  cell_height;    /* height in pixels of a character */
    unsigned int  cursor_size;    /* in % of cell height */
    int           cursor_visible; /* cursor visibility */
    unsigned int  attr;           /* default fill attributes (screen colors) */
    unsigned int  popup_attr ;    /* pop-up color attributes */
    unsigned int  history_size;   /* number of commands in history buffer */
    unsigned int  history_mode;   /* flag if commands are not stored twice in buffer */
    unsigned int  insert_mode;    /* TRUE to insert text at the cursor location; FALSE to overwrite it */
    unsigned int  menu_mask;      /* MK_CONTROL MK_SHIFT mask to drive submenu opening */
    unsigned int  quick_edit;     /* whether mouse ops are sent to app or used for content selection */
    unsigned int  sb_width;       /* active screen buffer width */
    unsigned int  sb_height;      /* active screen buffer height */
    unsigned int  win_width;      /* size (in cells) of visible part of window (width & height) */
    unsigned int  win_height;
    COORD         win_pos;        /* position (in cells) of visible part of screen buffer in window */
    unsigned int  edition_mode;   /* edition mode flavor while line editing */
    unsigned int  close_on_exit;  /* whether conhost closes when all children have terminated */
    unsigned int  font_pitch_family;
    unsigned int  font_weight;
    WCHAR         face_name[LF_FACESIZE];
    unsigned int  history_buffers;  /* number of history buffers; only kept */
    BOOL          fixed_pos;        /* whether the window opens at screen_pos */
    POINT         screen_pos;
};

static const char *debugstr_config( const struct console_config *config )
{
    return wine_dbg_sprintf( "cell=(%u,%u) cursor=(%d,%d) attr=%02x pop-up=%02x font=%s/%u/%u "
                             "hist=%u/%d flags=%c%c msk=%08x sb=(%u,%u) win=(%u,%u)x(%u,%u) edit=%u "
                             "close_on_exit=%u",
                             config->cell_width, config->cell_height, config->cursor_size,
                             config->cursor_visible, config->attr, config->popup_attr,
                             wine_dbgstr_w(config->face_name), config->font_pitch_family,
                             config->font_weight, config->history_size,
                             config->history_mode ? 1 : 2,
                             config->insert_mode ? 'I' : 'i',
                             config->quick_edit ? 'Q' : 'q',
                             config->menu_mask, config->sb_width, config->sb_height,
                             config->win_pos.X, config->win_pos.Y, config->win_width,
                             config->win_height, config->edition_mode, config->close_on_exit );
}

static const char *debugstr_logfont( const LOGFONTW *lf, unsigned int ft )
{
    return wine_dbg_sprintf( "%s%s%s%s  lfHeight=%ld lfWidth=%ld lfEscapement=%ld "
                             "lfOrientation=%ld lfWeight=%ld lfItalic=%u lfUnderline=%u "
                             "lfStrikeOut=%u lfCharSet=%u lfPitchAndFamily=%u lfFaceName=%s",
                             (ft & RASTER_FONTTYPE) ? "raster" : "",
                             (ft & TRUETYPE_FONTTYPE) ? "truetype" : "",
                             ((ft & (RASTER_FONTTYPE|TRUETYPE_FONTTYPE)) == 0) ? "vector" : "",
                             (ft & DEVICE_FONTTYPE) ? "|device" : "",
                             lf->lfHeight, lf->lfWidth, lf->lfEscapement, lf->lfOrientation,
                             lf->lfWeight, lf->lfItalic, lf->lfUnderline, lf->lfStrikeOut,
                             lf->lfCharSet,  lf->lfPitchAndFamily, wine_dbgstr_w( lf->lfFaceName ));
}

static const char *debugstr_textmetric( const TEXTMETRICW *tm, unsigned int ft )
{
        return wine_dbg_sprintf( "%s%s%s%s tmHeight=%ld tmAscent=%ld tmDescent=%ld "
                                 "tmAveCharWidth=%ld tmMaxCharWidth=%ld tmWeight=%ld "
                                 "tmPitchAndFamily=%u tmCharSet=%u",
                                 (ft & RASTER_FONTTYPE) ? "raster" : "",
                                 (ft & TRUETYPE_FONTTYPE) ? "truetype" : "",
                                 ((ft & (RASTER_FONTTYPE|TRUETYPE_FONTTYPE)) == 0) ? "vector" : "",
                                 (ft & DEVICE_FONTTYPE) ? "|device" : "",
                                 tm->tmHeight, tm->tmAscent, tm->tmDescent, tm->tmAveCharWidth,
                                 tm->tmMaxCharWidth, tm->tmWeight, tm->tmPitchAndFamily,
                                 tm->tmCharSet );
}

/* read the basic configuration from any console key or subkey */
static void load_registry_key( HKEY key, struct console_config *config )
{
    DWORD type, count, val, i;
    WCHAR color_name[13];

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"CloseOnExit", 0, &type, (BYTE *)&val, &count ))
        config->close_on_exit = val;

    for (i = 0; i < ARRAY_SIZE(config->color_map); i++)
    {
        wsprintfW( color_name, L"ColorTable%02d", i );
        count = sizeof(val);
        if (!RegQueryValueExW( key, color_name, 0, &type, (BYTE *)&val, &count ))
            config->color_map[i] = val;
    }

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"CursorSize", 0, &type, (BYTE *)&val, &count ))
        config->cursor_size = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"CursorVisible", 0, &type, (BYTE *)&val, &count ))
        config->cursor_visible = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"EditionMode", 0, &type, (BYTE *)&val, &count ))
        config->edition_mode = val;

    count = sizeof(config->face_name);
    RegQueryValueExW( key, L"FaceName", 0, &type, (BYTE *)&config->face_name, &count );

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"FontFamily", 0, &type, (BYTE *)&val, &count ) ||
        !RegQueryValueExW( key, L"FontPitchFamily", 0, &type, (BYTE *)&val, &count ))
        config->font_pitch_family = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"FontSize", 0, &type, (BYTE *)&val, &count ))
    {
        int height = HIWORD(val);
        int width  = LOWORD(val);
        unsigned int dpi = GetDpiForSystem();
        DWORD pixels;

        /* Windows' property sheet writes pixels (see mark_font_size) */
        count = sizeof(pixels);
        if (win4wine_external_shell() &&
            !RegQueryValueExW( key, L"Win4WineFontPixels", 0, &type, (BYTE *)&pixels, &count ) && pixels == val)
        {
            dpi = USER_DEFAULT_SCREEN_DPI;
            config->cell_width = 0;  /* a TrueType font's comes from its height */
            if (!val)
            {
                /* the sheet's way to say the OEM font: vga932.fon or vgaoem.fon */
                wcscpy( config->face_name, L"Terminal" );
                config->font_pitch_family = FF_MODERN;
                width  = 8;
                height = GetOEMCP() == 932 ? 18 : 12;
            }
        }

        /* A value of zero reflects the default settings */
        if (height) config->cell_height = MulDiv( height, dpi, USER_DEFAULT_SCREEN_DPI );
        if (width)  config->cell_width  = MulDiv( width,  dpi, USER_DEFAULT_SCREEN_DPI );
    }

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"FontWeight", 0, &type, (BYTE *)&val, &count ))
        config->font_weight = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"HistoryBufferSize", 0, &type, (BYTE *)&val, &count ))
        config->history_size = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"HistoryNoDup", 0, &type, (BYTE *)&val, &count ))
        config->history_mode = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"wszInsertMode", 0, &type, (BYTE *)&val, &count ))
        config->insert_mode = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"MenuMask", 0, &type, (BYTE *)&val, &count ))
        config->menu_mask = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"PopupColors", 0, &type, (BYTE *)&val, &count ))
        config->popup_attr = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"QuickEdit", 0, &type, (BYTE *)&val, &count ))
        config->quick_edit = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"ScreenBufferSize", 0, &type, (BYTE *)&val, &count ))
    {
        config->sb_height = HIWORD(val);
        config->sb_width  = LOWORD(val);
    }

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"ScreenColors", 0, &type, (BYTE *)&val, &count ))
        config->attr = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"WindowSize", 0, &type, (BYTE *)&val, &count ))
    {
        config->win_height = HIWORD(val);
        config->win_width  = LOWORD(val);
    }

    if (!win4wine_external_shell()) return;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"InsertMode", 0, &type, (BYTE *)&val, &count ))
        config->insert_mode = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"NumberOfHistoryBuffers", 0, &type, (BYTE *)&val, &count ))
        config->history_buffers = val;

    count = sizeof(val);
    if (!RegQueryValueExW( key, L"WindowPosition", 0, &type, (BYTE *)&val, &count ))
    {
        config->fixed_pos = TRUE;
        config->screen_pos.x = (short)LOWORD(val);
        config->screen_pos.y = (short)HIWORD(val);
    }
}

/* The raster fonts of the property sheet. Japanese Windows' Terminal has the
 * shapes of MS Gothic, in cells of its own (see update_console_font), and that
 * is the font its consoles are drawn with here. */
static BOOL is_raster_font( const struct console_config *config )
{
    return !(config->font_pitch_family & TMPF_TRUETYPE) && !wcsicmp( config->face_name, L"Terminal" );
}

static const WCHAR ms_gothicW[] = L"\xff2d\xff33 \x30b4\x30b7\x30c3\x30af";

/* The console's raster fonts in all their sizes: Windows loads them at startup
 * ([386Enh] in system.ini), they are not in the registry's list of fonts. */
static void load_raster_fonts(void)
{
    static const WCHAR *names[] = { L"dosapp.fon", L"cga40woa.fon", L"cga80woa.fon", L"ega40woa.fon", L"ega80woa.fon" };
    WCHAR path[MAX_PATH + 24];
    unsigned int i, len = GetWindowsDirectoryW( path, MAX_PATH );
    static BOOL loaded;

    if (loaded) return;
    loaded = TRUE;
    for (i = 0; i < ARRAY_SIZE(names); i++)
    {
        swprintf( path + len, ARRAY_SIZE(path) - len, L"\\Fonts\\%s", names[i] );
        if (GetFileAttributesW( path ) != INVALID_FILE_ATTRIBUTES) AddFontResourceExW( path, FR_PRIVATE, NULL );
    }
}

static void map_raster_font( struct console_config *config )
{
    if (!is_raster_font( config )) return;
    if (GetOEMCP() != 932)
    {
        load_raster_fonts();
        return;
    }
    wcscpy( config->face_name, ms_gothicW );
    config->font_pitch_family = FF_MODERN | TMPF_TRUETYPE | TMPF_VECTOR;
}

static BOOL read_file( HANDLE file, void *buffer, DWORD size )
{
    DWORD read;
    return ReadFile( file, buffer, size, &read, NULL ) && read == size;
}

/* A shortcut (the public shell link file format) */
enum { LINK_HAS_IDLIST = 1, LINK_HAS_LINKINFO = 2, LINK_HAS_NAME = 4, LINK_HAS_ICON = 0x40, LINK_IS_UNICODE = 0x80 };

/* Opens a shortcut and goes to its strings */
static HANDLE open_link( const WCHAR *link, DWORD header[19] )
{
    HANDLE file;
    DWORD size;
    WORD len;

    file = CreateFileW( link, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        NULL, OPEN_EXISTING, 0, 0 );
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (!read_file( file, header, 19 * sizeof(DWORD) ) || header[0] != 19 * sizeof(DWORD)) goto failed;
    if (header[5] & LINK_HAS_IDLIST)
    {
        if (!read_file( file, &len, sizeof(len) )) goto failed;
        SetFilePointer( file, len, NULL, FILE_CURRENT );
    }
    if (header[5] & LINK_HAS_LINKINFO)
    {
        if (!read_file( file, &size, sizeof(size) ) || size < sizeof(size) || size > 0x100000) goto failed;
        SetFilePointer( file, size - sizeof(size), NULL, FILE_CURRENT );
    }
    return file;

failed:
    CloseHandle( file );
    return 0;
}

/* The console settings in a shortcut: what Windows' property sheet saves there */
static void load_link( const WCHAR *link, struct console_config *config )
{
    DWORD header[19], flag;
    NT_CONSOLE_PROPS props;
    HANDLE file;
    WORD len;

    if (!(file = open_link( link, header ))) return;
    for (flag = LINK_HAS_NAME; flag <= LINK_HAS_ICON; flag <<= 1)
    {
        if (!(header[5] & flag)) continue;
        if (!read_file( file, &len, sizeof(len) )) goto done;
        SetFilePointer( file, header[5] & LINK_IS_UNICODE ? len * sizeof(WCHAR) : len, NULL, FILE_CURRENT );
    }
    for (;;)
    {
        if (!read_file( file, &props.dbh, sizeof(props.dbh) ) || props.dbh.cbSize < sizeof(props.dbh) ||
            props.dbh.cbSize > 0x100000) goto done;
        if (props.dbh.dwSignature == NT_CONSOLE_PROPS_SIG) break;
        SetFilePointer( file, props.dbh.cbSize - sizeof(props.dbh), NULL, FILE_CURRENT );
    }
    if (props.dbh.cbSize < sizeof(props) ||
        !read_file( file, (char *)&props + sizeof(props.dbh), sizeof(props) - sizeof(props.dbh) )) goto done;

    TRACE( "Loading console settings of %s\n", debugstr_w(link) );
    config->attr         = props.wFillAttribute & 0xff;
    config->popup_attr   = props.wPopupFillAttribute & 0xff;
    config->win_width    = max( 1, props.dwWindowSize.X );
    config->win_height   = max( 1, props.dwWindowSize.Y );
    config->sb_width     = max( config->win_width, props.dwScreenBufferSize.X );
    config->sb_height    = max( config->win_height, props.dwScreenBufferSize.Y );
    config->fixed_pos    = !props.bAutoPosition;
    config->screen_pos.x = props.dwWindowOrigin.X;
    config->screen_pos.y = props.dwWindowOrigin.Y;
    config->cursor_size  = max( 1, min( props.uCursorSize, 100 ));
    config->quick_edit   = !!props.bQuickEdit;
    config->insert_mode  = !!props.bInsertMode;
    config->history_mode = !!props.bHistoryNoDup;
    config->history_size = max( 1, min( props.uHistoryBufferSize, 999 ));
    config->history_buffers = props.uNumberOfHistoryBuffers;
    memcpy( config->color_map, props.ColorTable, sizeof(config->color_map) );

    props.FaceName[LF_FACESIZE - 1] = 0;
    if (props.FaceName[0] && props.dwFontSize.Y > 0)
    {
        /* pixels; the width of a TrueType font comes from its height */
        wcscpy( config->face_name, props.FaceName );
        config->font_pitch_family = props.uFontFamily;
        config->font_weight = props.uFontWeight;
        config->cell_height = props.dwFontSize.Y;
        config->cell_width  = props.uFontFamily & TMPF_TRUETYPE ? 0 : max( 0, props.dwFontSize.X );
    }

done:
    CloseHandle( file );
}

/* load config from registry, and from the shortcut that the console was opened with */
static void load_config( const WCHAR *key_name, const WCHAR *sheet_key, const WCHAR *link,
                         struct console_config *config )
{
    static const COLORREF color_map[] =
    {
        RGB(0x00, 0x00, 0x00), RGB(0x00, 0x00, 0x80), RGB(0x00, 0x80, 0x00), RGB(0x00, 0x80, 0x80),
        RGB(0x80, 0x00, 0x00), RGB(0x80, 0x00, 0x80), RGB(0x80, 0x80, 0x00), RGB(0xC0, 0xC0, 0xC0),
        RGB(0x80, 0x80, 0x80), RGB(0x00, 0x00, 0xFF), RGB(0x00, 0xFF, 0x00), RGB(0x00, 0xFF, 0xFF),
        RGB(0xFF, 0x00, 0x00), RGB(0xFF, 0x00, 0xFF), RGB(0xFF, 0xFF, 0x00), RGB(0xFF, 0xFF, 0xFF)
    };

    HKEY key, app_key;

    TRACE( "Loading default console settings\n" );

    memcpy( config->color_map, color_map, sizeof(color_map) );
    memset( config->face_name, 0, sizeof(config->face_name) );
    config->cursor_size       = 25;
    config->cursor_visible    = 1;
    config->font_pitch_family = FIXED_PITCH | FF_DONTCARE;
    config->cell_height       = MulDiv( 16, GetDpiForSystem(), USER_DEFAULT_SCREEN_DPI );
    config->cell_width        = MulDiv( 8,  GetDpiForSystem(), USER_DEFAULT_SCREEN_DPI );
    config->font_weight       = FW_NORMAL;

    config->history_size = 50;
    config->history_mode = 0;
    config->insert_mode  = 1;
    config->menu_mask    = 0;
    config->popup_attr   = 0xF5;
    config->quick_edit   = 0;
    config->sb_height    = win4wine_external_shell() ? 300 : 150;
    config->sb_width     = 80;
    /* Windows writes light grey on black */
    config->attr         = win4wine_external_shell() ? 0x0007 : 0x000F;
    config->win_height   = 25;
    config->win_width    = 80;
    config->win_pos.X    = 0;
    config->win_pos.Y    = 0;
    config->edition_mode = 0;
    config->close_on_exit= 1;
    config->history_buffers = 4;
    config->fixed_pos    = FALSE;
    config->screen_pos.x = config->screen_pos.y = 0;

    /* Load default console settings */
    if (!RegOpenKeyW( HKEY_CURRENT_USER, L"Console", &key ))
    {
        load_registry_key( key, config );
        /* Wine's white on black was saved with the other defaults at the first
         * console, before the default was Windows' light grey; nobody chose it. */
        if (win4wine_external_shell() && config->attr == 0x000F &&
            RegQueryValueExW( key, L"Win4WineScreenColors", 0, NULL, NULL, NULL ))
            config->attr = 0x0007;

        /* ReactOS's property sheet does not write shortcuts: what it saved in the registry is newer */
        if (link && win4wine_shell() == WIN4WINE_SHELL_REACTOS) load_link( link, config );

        /* Load app-specific console settings (if any) */
        if (key_name && !RegOpenKeyW( key, key_name, &app_key ))
        {
            TRACE( "Loading %s console settings\n", wine_dbgstr_w(key_name) );
            load_registry_key( app_key, config );
            RegCloseKey( app_key );
        }
        /* Windows 7's and ReactOS's property sheets have their own name for the key */
        if (sheet_key && !RegOpenKeyW( key, sheet_key, &app_key ))
        {
            TRACE( "Loading %s console settings\n", wine_dbgstr_w(sheet_key) );
            load_registry_key( app_key, config );
            RegCloseKey( app_key );
        }
        RegCloseKey( key );
    }
    if (link && win4wine_shell() != WIN4WINE_SHELL_REACTOS) load_link( link, config );
    if (win4wine_external_shell()) map_raster_font( config );
    TRACE( "%s\n", debugstr_config( config ));
}

static void save_registry_key( HKEY key, const struct console_config *config, BOOL save_all )
{
    struct console_config default_config;
    DWORD val, width, height, i;
    WCHAR color_name[13];

    TRACE( "%s\n", debugstr_config( config ));

    if (!save_all)
        load_config( NULL, NULL, NULL, &default_config );

    if (save_all || config->close_on_exit != default_config.close_on_exit)
    {
        val = config->close_on_exit;
        RegSetValueExW( key, L"CloseOnExit", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    for (i = 0; i < ARRAY_SIZE(config->color_map); i++)
    {
        if (save_all || config->color_map[i] != default_config.color_map[i])
        {
            wsprintfW( color_name, L"ColorTable%02d", i );
            val = config->color_map[i];
            RegSetValueExW( key, color_name, 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
        }
    }

    if (save_all || config->cursor_size != default_config.cursor_size)
    {
        val = config->cursor_size;
        RegSetValueExW( key, L"CursorSize", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->cursor_visible != default_config.cursor_visible)
    {
        val = config->cursor_visible;
        RegSetValueExW( key, L"CursorVisible", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->edition_mode != default_config.edition_mode)
    {
        val = config->edition_mode;
        RegSetValueExW( key, L"EditionMode", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || lstrcmpW( config->face_name, default_config.face_name ))
    {
        RegSetValueExW( key, L"FaceName", 0, REG_SZ, (BYTE *)&config->face_name,
                        (lstrlenW(config->face_name) + 1) * sizeof(WCHAR) );
    }

    if (save_all || config->font_pitch_family != default_config.font_pitch_family)
    {
        val = config->font_pitch_family;
        RegSetValueExW( key, L"FontFamily", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->cell_height != default_config.cell_height ||
        config->cell_width != default_config.cell_width)
    {
        width  = MulDiv( config->cell_width,  USER_DEFAULT_SCREEN_DPI, GetDpiForSystem() );
        height = MulDiv( config->cell_height, USER_DEFAULT_SCREEN_DPI, GetDpiForSystem() );
        val = MAKELONG( width, height );

        RegSetValueExW( key, L"FontSize", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
        if (win4wine_external_shell()) RegDeleteValueW( key, L"Win4WineFontPixels" );
    }

    if (save_all || config->font_weight != default_config.font_weight)
    {
        val = config->font_weight;
        RegSetValueExW( key, L"FontWeight", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->history_size != default_config.history_size)
    {
        val = config->history_size;
        RegSetValueExW( key, L"HistoryBufferSize", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->history_mode != default_config.history_mode)
    {
        val = config->history_mode;
        RegSetValueExW( key, L"HistoryNoDup", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->insert_mode != default_config.insert_mode)
    {
        val = config->insert_mode;
        RegSetValueExW( key, L"InsertMode", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->menu_mask != default_config.menu_mask)
    {
        val = config->menu_mask;
        RegSetValueExW( key, L"MenuMask", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->popup_attr != default_config.popup_attr)
    {
        val = config->popup_attr;
        RegSetValueExW( key, L"PopupColors", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->quick_edit != default_config.quick_edit)
    {
        val = config->quick_edit;
        RegSetValueExW( key, L"QuickEdit", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->sb_width != default_config.sb_width ||
        config->sb_height != default_config.sb_height)
    {
        val = MAKELONG(config->sb_width, config->sb_height);
        RegSetValueExW( key, L"ScreenBufferSize", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->attr != default_config.attr)
    {
        val = config->attr;
        RegSetValueExW( key, L"ScreenColors", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
        /* White in the defaults is the user's choice from here on (see load_config) */
        if (save_all && win4wine_external_shell())
            RegSetValueExW( key, L"Win4WineScreenColors", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }

    if (save_all || config->win_width != default_config.win_width ||
        config->win_height != default_config.win_height)
    {
        val = MAKELONG( config->win_width, config->win_height );
        RegSetValueExW( key, L"WindowSize", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }
}

static void save_config( const WCHAR *key_name, const struct console_config *config )
{
    HKEY key, app_key;

    TRACE( "Saving %s console settings\n", key_name ? debugstr_w( key_name ) : "default" );

    if (RegCreateKeyW( HKEY_CURRENT_USER, L"Console", &key ))
    {
        ERR("Can't open registry for saving\n");
        return;
    }

    if (key_name)
    {
        if (RegCreateKeyW( key, key_name, &app_key ))
        {
            ERR("Can't open registry for saving\n");
        }
        else
        {
            save_registry_key( app_key, config, FALSE );
            RegCloseKey( app_key );
        }
    }
    else save_registry_key( key, config, TRUE );
    RegCloseKey(key);
}

/* fill memory DC with current cells values */
static void fill_mem_dc( struct console *console, const RECT *update )
{
    unsigned int i, j, k;
    BOOL wide;
    unsigned int attr;
    char_info_t *cell;
    HFONT old_font;
    HBRUSH brush;
    WCHAR *line;
    INT *dx;
    RECT r;

    if (!console->window->font || !console->window->bitmap)
        return;

    if (!(line = malloc( (update->right - update->left + 2) * sizeof(WCHAR))) ) return;
    dx = malloc( (update->right - update->left + 2) * sizeof(*dx) );

    old_font = SelectObject( console->window->mem_dc, console->window->font );
    wide = wide_cells( console );
    for (j = update->top; j <= update->bottom; j++)
    {
        cell = &console->active->data[j * console->active->width];
        for (i = update->left; i <= update->right; i++)
        {
            unsigned int n = 0, halves = wide ? COMMON_LVB_LEADING_BYTE | COMMON_LVB_TRAILING_BYTE : 0;

            /* A double-width character starts the run at its leading cell. */
            if (halves && i > 0 && (cell[i].attr & COMMON_LVB_TRAILING_BYTE) &&
                (cell[i - 1].attr & COMMON_LVB_LEADING_BYTE) && cell[i - 1].ch == cell[i].ch)
                i--;
            attr = cell[i].attr & ~halves;
            SetBkColor( console->window->mem_dc, console->active->color_map[(attr >> 4) & 0x0F] );
            SetTextColor( console->window->mem_dc, console->active->color_map[attr & 0x0F] );
            for (k = i; k <= update->right && (cell[k].attr & ~halves) == attr; k++)
            {
                /* Both halves of a double-width character make one glyph two
                 * cells wide (wide_cells); a lone half shows as blank. */
                if (halves && (cell[k].attr & COMMON_LVB_LEADING_BYTE) && k + 1 < console->active->width &&
                    (cell[k + 1].attr & COMMON_LVB_TRAILING_BYTE) && cell[k + 1].ch == cell[k].ch)
                {
                    line[n] = cell[k].ch;
                    dx[n++] = 2 * console->active->font.width;
                    k++;
                    continue;
                }
                line[n] = cell[k].attr & halves ? ' ' : cell[k].ch;
                dx[n++] = console->active->font.width;
            }
            if (k > update->right + 1) k = update->right + 1;
            if (console->window->pad_top || console->window->pad_bottom)
            {
                /* A font smaller than its cells (update_console_font): the
                 * Japanese XP console draws a half-width character one pixel
                 * right of its cell and centred, a double-width one at the
                 * cells' left and bottom (measured on the reference machine
                 * in its default 8x18 cells with the 16 pixel font). */
                unsigned int m, x = i * console->active->font.width;
                if ((brush = CreateSolidBrush( console->active->color_map[(attr >> 4) & 0x0F] )))
                {
                    SetRect( &r, x, j * console->active->font.height, k * console->active->font.width,
                             (j + 1) * console->active->font.height );
                    FillRect( console->window->mem_dc, &r, brush );
                    DeleteObject( brush );
                }
                SetBkMode( console->window->mem_dc, TRANSPARENT );
                for (m = 0; m < n; x += dx[m++])
                {
                    BOOL two = dx[m] > (INT)console->active->font.width;
                    if (line[m] == ' ') continue;
                    ExtTextOutW( console->window->mem_dc, x + (two ? 0 : 1), j * console->active->font.height +
                                 console->window->pad_top + (two ? console->window->pad_bottom : 0),
                                 0, NULL, &line[m], 1, NULL );
                }
                SetBkMode( console->window->mem_dc, OPAQUE );
            }
            else
            {
                ExtTextOutW( console->window->mem_dc, i * console->active->font.width,
                             j * console->active->font.height, 0, NULL, line, n, dx );
                if (console->window->ext_leading &&
                    (brush = CreateSolidBrush( console->active->color_map[(attr >> 4) & 0x0F] )))
                {
                    r.left   = i * console->active->font.width;
                    r.top    = (j + 1) * console->active->font.height - console->window->ext_leading;
                    r.right  = k * console->active->font.width;
                    r.bottom = (j + 1) * console->active->font.height;
                    FillRect( console->window->mem_dc, &r, brush );
                    DeleteObject( brush );
                }
            }
            i = k - 1;
        }
    }
    SelectObject( console->window->mem_dc, old_font );
    free( dx );
    free( line );
}

/* set a new position for the cursor */
static void update_window_cursor( struct console *console )
{
    if (!console->active->cursor_visible || console->win != GetFocus()) return;

    SetCaretPos( (get_bounded_cursor_x( console->active ) - console->active->win.left) * console->active->font.width,
                 (console->active->cursor_y - console->active->win.top)  * console->active->font.height );
    ShowCaret( console->win );
}

/* sets a new shape for the cursor */
static void shape_cursor( struct console *console )
{
    int size = console->active->cursor_size;

    if (console->active->cursor_visible && console->win == GetFocus()) DestroyCaret();
    if (console->window->cursor_bitmap) DeleteObject( console->window->cursor_bitmap );
    console->window->cursor_bitmap = NULL;
    console->window->cursor_visible = FALSE;

    if (size != 100)
    {
        int w16b; /* number of bytes per row, aligned on word size */
        int i, j, nbl;
        BYTE *ptr;

        w16b = ((console->active->font.width + 15) & ~15) / 8;
        ptr = calloc( w16b, console->active->font.height );
        if (!ptr) return;
        nbl = max( (console->active->font.height * size) / 100, 1 );
        /* XP rounds up: 25% of an 18-pixel cell is 5 rows (reference machine). */
        if (win4wine_external_shell())
            nbl = min( max( (console->active->font.height * size + 99) / 100, 1 ), console->active->font.height );
        for (j = console->active->font.height - nbl; j < console->active->font.height; j++)
        {
            for (i = 0; i < console->active->font.width; i++)
            {
                ptr[w16b * j + (i / 8)] |= 0x80 >> (i & 7);
            }
        }
        console->window->cursor_bitmap = CreateBitmap( console->active->font.width,
                                                       console->active->font.height, 1, 1, ptr );
        free(ptr);
    }
}

static void update_window( struct console *console )
{
    unsigned int win_width, win_height;
    BOOL update_all = FALSE;
    int dx, dy;
    RECT r;

    console->window->update_state = UPDATE_BUSY;

    if (console->window->sb_width != console->active->width ||
        console->window->sb_height != console->active->height ||
        (!console->window->bitmap && IsWindowVisible( console->win )))
    {
        console->window->sb_width  = console->active->width;
        console->window->sb_height = console->active->height;

        if (console->active->width && console->active->height && console->window->font)
        {
            HBITMAP bitmap;
            HDC dc;
            RECT r;

            if (!(dc = GetDC( console->win ))) return;

            bitmap = CreateCompatibleBitmap( dc,
                                             console->active->width  * console->active->font.width,
                                             console->active->height * console->active->font.height );
            ReleaseDC( console->win, dc );
            SelectObject( console->window->mem_dc, bitmap );

            if (console->window->bitmap) DeleteObject( console->window->bitmap );
            console->window->bitmap = bitmap;
            SetRect( &r, 0, 0, console->active->width - 1, console->active->height - 1 );
            fill_mem_dc( console, &r );
        }

        empty_update_rect( console->active, &console->window->update );
        update_all = TRUE;
    }

    /* compute window size from desired client size */
    win_width  = console->active->win.right - console->active->win.left + 1;
    win_height = console->active->win.bottom - console->active->win.top + 1;

    if (update_all || win_width != console->window->win_width ||
        win_height != console->window->win_height)
    {
        console->window->win_width  = win_width;
        console->window->win_height = win_height;

        r.left   = r.top = 0;
        r.right  = win_width  * console->active->font.width;
        r.bottom = win_height * console->active->font.height;
        AdjustWindowRectEx( &r, GetWindowLongW( console->win, GWL_STYLE ), FALSE,
                            GetWindowLongW( console->win, GWL_EXSTYLE ) );

        dx = dy = 0;
        if (console->active->width > win_width)
        {
            dy = GetSystemMetrics( SM_CYHSCROLL );
            SetScrollRange( console->win, SB_HORZ, 0, console->active->width - win_width, FALSE );
            SetScrollPos( console->win, SB_VERT, console->active->win.top, FALSE );
            ShowScrollBar( console->win, SB_HORZ, TRUE );
        }
        else
        {
            ShowScrollBar( console->win, SB_HORZ, FALSE );
        }

        if (console->active->height > win_height)
        {
            dx = GetSystemMetrics( SM_CXVSCROLL );
            SetScrollRange( console->win, SB_VERT, 0, console->active->height - win_height, FALSE );
            SetScrollPos( console->win, SB_VERT, console->active->win.top, FALSE );
            ShowScrollBar( console->win, SB_VERT, TRUE );
        }
        else
            ShowScrollBar( console->win, SB_VERT, FALSE );

        dx += r.right - r.left;
        dy += r.bottom - r.top;
        SetWindowPos( console->win, 0, 0, 0, dx, dy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE );

        SystemParametersInfoW( SPI_GETWORKAREA, 0, &r, 0 );
        console->active->max_width  = (r.right - r.left) / console->active->font.width;
        console->active->max_height = (r.bottom - r.top - GetSystemMetrics( SM_CYCAPTION )) /
            console->active->font.height;

        InvalidateRect( console->win, NULL, FALSE );
        UpdateWindow( console->win );
        update_all = TRUE;
    }
    else if (console->active->win.left != console->window->win_pos.X ||
             console->active->win.top  != console->window->win_pos.Y)
    {
        ScrollWindow( console->win,
                      (console->window->win_pos.X - console->active->win.left) * console->active->font.width,
                      (console->window->win_pos.Y - console->active->win.top)  * console->active->font.height,
                      NULL, NULL );
        SetScrollPos( console->win, SB_HORZ, console->active->win.left, TRUE );
        SetScrollPos( console->win, SB_VERT, console->active->win.top, TRUE );
        InvalidateRect( console->win, NULL, FALSE );
    }

    console->window->win_pos.X = console->active->win.left;
    console->window->win_pos.Y = console->active->win.top;

    if (console->window->update.top  <= console->window->update.bottom &&
        console->window->update.left <= console->window->update.right)
    {
        RECT *update = &console->window->update;
        r.left   = (update->left   - console->active->win.left)     * console->active->font.width;
        r.right  = (update->right  - console->active->win.left + 1) * console->active->font.width;
        r.top    = (update->top    - console->active->win.top)      * console->active->font.height;
        r.bottom = (update->bottom - console->active->win.top + 1)  * console->active->font.height;
        fill_mem_dc( console, update );
        empty_update_rect( console->active, &console->window->update );
        InvalidateRect( console->win, &r, FALSE );
        UpdateWindow( console->win );
    }

    if (update_all || console->active->cursor_size != console->window->cursor_size)
    {
        console->window->cursor_size = console->active->cursor_size;
        shape_cursor( console );
    }

    if (console->active->cursor_visible != console->window->cursor_visible)
    {
        console->window->cursor_visible = console->active->cursor_visible;
        if (console->win == GetFocus())
        {
            if (console->window->cursor_visible)
            {
                CreateCaret( console->win, console->window->cursor_bitmap,
                             console->active->font.width, console->active->font.height );
                update_window_cursor( console );
            }
            else
                DestroyCaret();
        }
    }

    if (update_all || get_bounded_cursor_x( console->active ) != console->window->cursor_pos.X ||
        console->active->cursor_y != console->window->cursor_pos.Y)
    {
        console->window->cursor_pos.X = get_bounded_cursor_x( console->active );
        console->window->cursor_pos.Y = console->active->cursor_y;
        update_window_cursor( console );
    }

    console->window->update_state = UPDATE_NONE;
}

/* get the relevant information from the font described in lf and store them in config */
static HFONT select_font_config( struct console_config *config, unsigned int cp, HWND hwnd,
                                 const LOGFONTW *lf )
{
    HFONT font, old_font;
    TEXTMETRICW tm;
    CPINFO cpinfo;
    HDC dc;

    if (!(dc = GetDC( hwnd ))) return NULL;
    if (!(font = CreateFontIndirectW( lf )))
    {
        ReleaseDC( hwnd, dc );
        return NULL;
    }

    old_font = SelectObject( dc, font );
    GetTextMetricsW( dc, &tm );
    SelectObject( dc, old_font );
    ReleaseDC( hwnd, dc );

    config->cell_width  = tm.tmAveCharWidth;
    config->cell_height = tm.tmHeight + tm.tmExternalLeading;
    config->font_weight = tm.tmWeight;
    lstrcpyW( config->face_name, lf->lfFaceName );

    /* FIXME: use maximum width for DBCS codepages since some chars take two cells */
    /* (an external shell gives such characters two cells, see wide_cells) */
    if (GetCPInfo( cp, &cpinfo ) && cpinfo.MaxCharSize == 2 && !win4wine_external_shell())
        config->cell_width  = tm.tmMaxCharWidth;

    return font;
}

static void fill_logfont( LOGFONTW *lf, const WCHAR *face_name, size_t face_name_size,
                          unsigned int height, unsigned int weight )
{
    lf->lfHeight         = height;
    lf->lfWidth          = 0;
    lf->lfEscapement     = 0;
    lf->lfOrientation    = 0;
    lf->lfWeight         = weight;
    lf->lfItalic         = FALSE;
    lf->lfUnderline      = FALSE;
    lf->lfStrikeOut      = FALSE;
    lf->lfCharSet        = DEFAULT_CHARSET;
    lf->lfOutPrecision   = OUT_DEFAULT_PRECIS;
    lf->lfClipPrecision  = CLIP_DEFAULT_PRECIS;
    lf->lfQuality        = DEFAULT_QUALITY;
    lf->lfPitchAndFamily = FIXED_PITCH | FF_DONTCARE;
    face_name_size = min( face_name_size, sizeof(lf->lfFaceName) - sizeof(WCHAR) );
    memcpy( lf->lfFaceName, face_name, face_name_size );
    lf->lfFaceName[face_name_size / sizeof(WCHAR)] = 0;
}

static BOOL set_console_font_cell( struct console *console, const LOGFONTW *logfont, unsigned int cell_height );

static BOOL set_console_font( struct console *console, const LOGFONTW *logfont )
{
    return set_console_font_cell( console, logfont, 0 );
}

/* CELL_HEIGHT, if larger than the font, gives the rows of a cell; the font
 * sits in their middle (wide_cells, see update_console_font). */
static BOOL set_console_font_cell( struct console *console, const LOGFONTW *logfont, unsigned int cell_height )
{
    struct font_info *font_info = &console->active->font;
    HFONT font, old_font;
    TEXTMETRICW tm;
    WCHAR face_name[LF_FACESIZE];
    CPINFO cpinfo;
    HDC dc;

    TRACE( "%s\n", debugstr_logfont( logfont, 0 ));

    if (console->window->font && !cell_height && !console->window->pad_top && !console->window->pad_bottom &&
        logfont->lfHeight == console->active->font.height &&
        (!logfont->lfWidth || logfont->lfWidth == console->active->font.width) &&
        logfont->lfWeight == console->active->font.weight &&
        !logfont->lfItalic && !logfont->lfUnderline && !logfont->lfStrikeOut &&
        console->active->font.face_len == wcslen( logfont->lfFaceName ) &&
        !memcmp( logfont->lfFaceName, console->active->font.face_name,
                 console->active->font.face_len * sizeof(WCHAR) ))
    {
        TRACE( "equal to current\n" );
        return TRUE;
    }

    if (!(dc = GetDC( console->win ))) return FALSE;
    if (!(font = CreateFontIndirectW( logfont )))
    {
        ReleaseDC( console->win, dc );
        return FALSE;
    }

    old_font = SelectObject( dc, font );
    GetTextMetricsW( dc, &tm );
    font_info->face_len = GetTextFaceW( dc, ARRAY_SIZE(face_name), face_name ) - 1;
    SelectObject( dc, old_font );
    ReleaseDC( console->win, dc );

    font_info->width  = tm.tmAveCharWidth;
    font_info->height = tm.tmHeight + tm.tmExternalLeading;
    font_info->pitch_family = tm.tmPitchAndFamily;
    font_info->weight = tm.tmWeight;

    free( font_info->face_name );
    font_info->face_name = malloc( font_info->face_len * sizeof(WCHAR) );
    memcpy( font_info->face_name, face_name, font_info->face_len * sizeof(WCHAR) );

    /* FIXME: use maximum width for DBCS codepages since some chars take two cells */
    if (GetCPInfo( console->output_cp, &cpinfo ) && cpinfo.MaxCharSize == 2 && !wide_cells( console ))
        font_info->width  = tm.tmMaxCharWidth;

    if (console->window->font) DeleteObject( console->window->font );
    console->window->font = font;
    console->window->ext_leading = tm.tmExternalLeading;
    console->window->pad_top = console->window->pad_bottom = 0;
    if (cell_height > font_info->height)
    {
        console->window->pad_top = (cell_height - font_info->height) / 2;
        console->window->pad_bottom = cell_height - font_info->height - console->window->pad_top;
        font_info->height = cell_height;
    }

    if (console->window->bitmap)
    {
        DeleteObject(console->window->bitmap);
        console->window->bitmap = NULL;
    }
    return TRUE;
}

struct font_chooser
{
    struct console *console;
    unsigned int    weight;
    LOGFONTW        lf;
};

/* check if the font family described in lf and tm is usable as a font for the renderer */
static BOOL validate_font( struct console *console, const LOGFONTW *lf,
                           const TEXTMETRICW *tm, DWORD type, int *weight )
{
    int w = 0x1;

    if (!tm) w |= 0x6;
    else if (!(type & RASTER_FONTTYPE))
    {
        w |= 0x2;
        if (tm->tmMaxCharWidth * (console->active->win.right - console->active->win.left + 1)
                < GetSystemMetrics(SM_CXSCREEN)
                && tm->tmHeight * (console->active->win.bottom - console->active->win.top + 1)
                < GetSystemMetrics(SM_CYSCREEN))
            w |= 0x4;
    }
    if ((lf->lfPitchAndFamily & 3) == FIXED_PITCH
            && (!tm || (!tm->tmItalic && !tm->tmUnderlined && !tm->tmStruckOut)))
        w |= 0x8;
    if (lf->lfCharSet == console->window->ui_charset
            && (!tm || tm->tmCharSet == console->window->ui_charset))
        w |= 0x10;
    if (lf->lfFaceName[0] != '@')
        w |= 0x20;

    if (weight) *weight = w;
    return w == 0x3f;
}

static int CALLBACK enum_first_font_proc( const LOGFONTW *lf, const TEXTMETRICW *tm,
                                          DWORD font_type, LPARAM lparam )
{
    struct font_chooser *fc = (struct font_chooser *)lparam;
    int weight;
    BOOL ret;

    TRACE( "%s\n", debugstr_logfont( lf, font_type ));
    TRACE( "%s\n", debugstr_textmetric( tm, font_type ));

    ret = validate_font( fc->console, lf, tm, font_type, &weight );
    if (weight > fc->weight)
    {
        fc->weight = weight;
        fc->lf = *lf;
    }
    return !ret;
}

static void set_first_font( struct console *console, struct console_config *config )
{
    LOGFONTW lf;
    struct font_chooser fc;

    TRACE("Looking for a suitable console font\n");

    memset( &lf, 0, sizeof(lf) );
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;

    memset( &fc, 0, sizeof(fc) );
    fc.console = console;

    EnumFontFamiliesExW( console->window->mem_dc, &lf, enum_first_font_proc, (LPARAM)&fc, 0);

    fc.lf.lfHeight = config->cell_height;
    fc.lf.lfWidth = config->cell_width;
    if (!fc.weight || !set_console_font( console, &fc.lf ))
        ERR("Unable to find a valid console font\n");

    /* Update active configuration */
    config->cell_width  = console->active->font.width;
    config->cell_height = console->active->font.height;
    config->font_pitch_family = console->active->font.pitch_family;
    memcpy( config->face_name, console->active->font.face_name,
            console->active->font.face_len * sizeof(WCHAR) );
    config->face_name[console->active->font.face_len] = 0;

    /* Save default console configuration to the registry */
    save_config( NULL, config );
}

/* Sets the font specified in the LOGFONT as the new console font */
/* WIDTH is the cell width asked for, or 0. With double-width cells (an
 * external shell), the font's height is that of the cell or twice its width,
 * whichever is smaller, and the rest of the cell is split above and below,
 * as the Japanese XP console lays out its default 8x18 cells with the 16
 * pixel font (measured on the reference machine; there, sizes chosen in the
 * properties are cells of half the height's width, which this keeps). */
void update_console_font( struct console *console, const WCHAR *face_name, size_t face_name_size,
                          unsigned int height, unsigned int width, unsigned int weight )
{
    unsigned int cell_height = 0;
    LOGFONTW lf;

    if (!console->window) return;

    if (wide_cells( console ) && width && 2 * width < height)
    {
        cell_height = height;
        height = 2 * width;
    }
    fill_logfont( &lf, face_name, face_name_size, height, weight );
    if (width && win4wine_external_shell() && !wcsicmp( lf.lfFaceName, L"Terminal" ))
    {
        /* The raster fonts have several widths for a height. */
        lf.lfWidth = width;
        lf.lfCharSet = OEM_CHARSET;
    }

    set_console_font_cell( console, &lf, cell_height );
}

/* get a cell from a relative coordinate in window (takes into account the scrolling) */
static COORD get_cell( struct console *console, LPARAM lparam )
{
    COORD c;
    c.X = console->active->win.left + (short)LOWORD(lparam) / console->active->font.width;
    c.Y = console->active->win.top + (short)HIWORD(lparam) / console->active->font.height;
    return c;
}

/* get the console bit mask equivalent to the VK_ status in key state */
static DWORD get_ctrl_state( BYTE *key_state)
{
    unsigned int ret = 0;

    GetKeyboardState(key_state);
    if (key_state[VK_SHIFT]    & 0x80)  ret |= SHIFT_PRESSED;
    if (key_state[VK_LCONTROL] & 0x80)  ret |= LEFT_CTRL_PRESSED;
    if (key_state[VK_RCONTROL] & 0x80)  ret |= RIGHT_CTRL_PRESSED;
    if (key_state[VK_LMENU]    & 0x80)  ret |= LEFT_ALT_PRESSED;
    if (key_state[VK_RMENU]    & 0x80)  ret |= RIGHT_ALT_PRESSED;
    if (key_state[VK_CAPITAL]  & 0x01)  ret |= CAPSLOCK_ON;
    if (key_state[VK_NUMLOCK]  & 0x01)  ret |= NUMLOCK_ON;
    if (key_state[VK_SCROLL]   & 0x01)  ret |= SCROLLLOCK_ON;

    return ret;
}

/* get the selection rectangle */
static void get_selection_rect( struct console *console, RECT *r )
{
    r->left   = (min(console->window->selection_start.X, console->window->selection_end.X) -
                 console->active->win.left) * console->active->font.width;
    r->top    = (min(console->window->selection_start.Y, console->window->selection_end.Y) -
                 console->active->win.top) * console->active->font.height;
    r->right  = (max(console->window->selection_start.X, console->window->selection_end.X) + 1 -
                 console->active->win.left) * console->active->font.width;
    r->bottom = (max(console->window->selection_start.Y, console->window->selection_end.Y) + 1 -
                 console->active->win.top) * console->active->font.height;
}

static void update_selection( struct console *console, HDC ref_dc )
{
    HDC dc;
    RECT r;

    get_selection_rect( console, &r );
    dc = ref_dc ? ref_dc : GetDC( console->win );
    if (!dc) return;

    if (console->win == GetFocus() && console->active->cursor_visible)
        HideCaret( console->win );
    InvertRect( dc, &r );
    if (dc != ref_dc)
        ReleaseDC( console->win, dc );
    if (console->win == GetFocus() && console->active->cursor_visible)
        ShowCaret( console->win );
}

static void move_selection( struct console *console, COORD c1, COORD c2 )
{
    RECT r;
    HDC dc;

    if (c1.X < 0 || c1.X >= console->active->width ||
        c2.X < 0 || c2.X >= console->active->width ||
        c1.Y < 0 || c1.Y >= console->active->height ||
        c2.Y < 0 || c2.Y >= console->active->height)
        return;

    get_selection_rect( console, &r );
    dc = GetDC( console->win );
    if (dc)
    {
        if (console->win == GetFocus() && console->active->cursor_visible)
            HideCaret( console->win );
        InvertRect( dc, &r );
    }
    console->window->selection_start = c1;
    console->window->selection_end   = c2;
    if (dc)
    {
        get_selection_rect( console, &r );
        InvertRect( dc, &r );
        ReleaseDC( console->win, dc );
        if (console->win == GetFocus() && console->active->cursor_visible)
            ShowCaret( console->win );
    }
}

/* Whether the menus have the words and keys of Windows' console: in the
 * external shells, in the languages those are known for. */
static BOOL windows_words(void)
{
    WORD language = PRIMARYLANGID( GetUserDefaultUILanguage() );
    return win4wine_external_shell() && (language == LANG_ENGLISH || language == LANG_JAPANESE);
}

/* Show the screen buffer from column x and row y on, as far as it goes. */
static void scroll_to( struct console *console, int x, int y )
{
    struct screen_buffer *buffer = console->active;
    int width = buffer->win.right - buffer->win.left + 1, height = buffer->win.bottom - buffer->win.top + 1;

    x = max( min( x, (int)buffer->width - width ), 0 );
    y = max( min( y, (int)buffer->height - height ), 0 );
    if (x == buffer->win.left && y == buffer->win.top) return;
    SetRect( &buffer->win, x, y, x + width - 1, y + height - 1 );
    update_window( console );
}

/* The keys of Edit > Scroll, as on Windows: the others do nothing. */
static void handle_scroll_key( struct console *console, WPARAM key )
{
    const RECT *win = &console->active->win;
    int page = win->bottom - win->top;
    BOOL ctrl = GetKeyState( VK_CONTROL ) < 0;

    switch (key)
    {
    case VK_UP:     scroll_to( console, win->left, win->top - 1 ); break;
    case VK_DOWN:   scroll_to( console, win->left, win->top + 1 ); break;
    case VK_LEFT:   scroll_to( console, win->left - 1, win->top ); break;
    case VK_RIGHT:  scroll_to( console, win->left + 1, win->top ); break;
    case VK_PRIOR:  scroll_to( console, win->left, win->top - page ); break;
    case VK_NEXT:   scroll_to( console, win->left, win->top + page ); break;
    case VK_HOME:   scroll_to( console, ctrl ? win->left : 0, ctrl ? 0 : win->top ); break;
    case VK_END:    scroll_to( console, ctrl ? win->left : console->active->width,
                               ctrl ? console->active->cursor_y - page : win->top ); break;
    case VK_RETURN:
    case VK_ESCAPE: console->window->scrolling = FALSE; break;
    case VK_SHIFT:
    case VK_CONTROL:
    case VK_MENU:   break;
    default:        MessageBeep( 0 ); break;
    }
}

/* the last row with something in it: Windows selects all to there */
static unsigned int last_text_row( struct console *console )
{
    unsigned int i = console->active->width * console->active->height;

    while (i && (console->active->data[i - 1].ch == ' ' || !console->active->data[i - 1].ch)) i--;
    return i ? (i - 1) / console->active->width : 0;
}

/* the number of cells of text at column x of row y, 0 when it is not there */
static unsigned int match_text( struct console *console, const WCHAR *text, BOOL match_case, unsigned int x, unsigned int y )
{
    const struct screen_buffer *buffer = console->active;
    const char_info_t *row = buffer->data + y * buffer->width;
    BOOL wide = wide_cells( console );
    unsigned int pos = x;

    if (wide && (row[x].attr & COMMON_LVB_TRAILING_BYTE)) return 0;
    for (; *text; text++)
    {
        if (pos >= buffer->width) return 0;
        if (row[pos].ch != *text && (match_case || towlower( row[pos].ch ) != towlower( *text ))) return 0;
        pos++;
        if (wide && pos < buffer->width && (row[pos].attr & COMMON_LVB_TRAILING_BYTE)) pos++;
    }
    return pos - x;
}

/* Select the next place of text, from the selection or an end of the buffer
 * on and around it, as Windows does. */
static BOOL find_text( struct console *console, const WCHAR *text, BOOL match_case, BOOL up )
{
    struct console_window *window = console->window;
    unsigned int width = console->active->width, count = width * console->active->height, pos, i, cells;
    const RECT *win = &console->active->win;
    COORD c, end;
    int x, y;

    if (!*text || !count) return FALSE;
    pos = window->in_selection ? window->selection_start.Y * width + window->selection_start.X : up ? 0 : count - 1;
    for (i = 0; i < count; i++)
    {
        pos = (pos + (up ? count - 1 : 1)) % count;
        if (!(cells = match_text( console, text, match_case, pos % width, pos / width ))) continue;

        c.X = pos % width;
        end.X = c.X + cells - 1;
        end.Y = c.Y = pos / width;
        TRACE( "%s at %d,%d-%d\n", debugstr_w( text ), c.X, c.Y, end.X );
        if (window->in_selection) update_selection( console, 0 );
        window->in_selection = window->marking = FALSE;
        x = c.X < win->left ? c.X : end.X > win->right ? win->left + end.X - win->right : win->left;
        y = c.Y < win->top ? c.Y : c.Y > win->bottom ? win->top + c.Y - win->bottom : win->top;
        scroll_to( console, x, y );
        UpdateWindow( console->win );
        window->selection_start = c;
        window->selection_end = end;
        update_selection( console, 0 );
        window->in_selection = TRUE;
        update_window_title( console );
        return TRUE;
    }
    return FALSE;
}

/* Windows' dialog has the classic controls under a visual style too. */
static void set_classic_controls( HWND dialog )
{
    HRESULT (WINAPI *set)(HWND, const WCHAR *, const WCHAR *);
    HMODULE theme = LoadLibraryW( L"uxtheme.dll" );
    HWND child;

    if (!theme || !(set = (void *)GetProcAddress( theme, "SetWindowTheme" ))) return;
    for (child = GetWindow( dialog, GW_CHILD ); child; child = GetWindow( child, GW_HWNDNEXT )) set( child, L"", L"" );
}

static INT_PTR WINAPI find_dialog_proc( HWND dialog, UINT msg, WPARAM wparam, LPARAM lparam )
{
    static const struct { WORD control, string; } texts[] =
    {
        { IDC_FIND_WHAT, IDS_FIND_WHAT }, { IDC_FIND_CASE, IDS_FIND_CASE }, { IDC_FIND_DIRECTION, IDS_FIND_DIRECTION },
        { IDC_FIND_UP, IDS_FIND_UP }, { IDC_FIND_DOWN, IDS_FIND_DOWN },
    };
    struct console *console = (struct console *)GetWindowLongPtrW( dialog, DWLP_USER );
    WCHAR text[256];
    unsigned int i;

    switch (msg)
    {
    case WM_INITDIALOG:
        SetWindowLongPtrW( dialog, DWLP_USER, lparam );
        for (i = 0; windows_words() && i < ARRAY_SIZE(texts); i++)
        {
            LoadStringW( GetModuleHandleW( NULL ), texts[i].string, text, ARRAY_SIZE(text) );
            SetDlgItemTextW( dialog, texts[i].control, text );
        }
        SendDlgItemMessageW( dialog, IDC_FIND_TEXT, EM_LIMITTEXT, ARRAY_SIZE(text) - 1, 0 );
        CheckRadioButton( dialog, IDC_FIND_UP, IDC_FIND_DOWN, IDC_FIND_DOWN );
        set_classic_controls( dialog );
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wparam))
        {
        case IDOK:
            GetDlgItemTextW( dialog, IDC_FIND_TEXT, text, ARRAY_SIZE(text) );
            if (!find_text( console, text, IsDlgButtonChecked( dialog, IDC_FIND_CASE ),
                            IsDlgButtonChecked( dialog, IDC_FIND_UP )))
                MessageBeep( 0 );
            return TRUE;
        case IDCANCEL:
            EnableWindow( console->win, TRUE );
            console->window->find_dialog = 0;
            DestroyWindow( dialog );
            return TRUE;
        }
        break;
    }
    return FALSE;
}

/* The dialog has no loop of its own: programs go on writing meanwhile. */
static void open_find_dialog( struct console *console )
{
    if (console->window->find_dialog) return;
    console->window->find_dialog = CreateDialogParamW( GetModuleHandleW( NULL ), MAKEINTRESOURCEW( IDD_FIND ),
                                                       console->win, find_dialog_proc, (LPARAM)console );
    if (console->window->find_dialog) EnableWindow( console->win, FALSE );
}

BOOL is_find_message( struct console *console, MSG *msg )
{
    return console->window && console->window->find_dialog && IsDialogMessageW( console->window->find_dialog, msg );
}

/* The window's title: Windows puts what is being done before the console's. */
void update_window_title( struct console *console )
{
    static const WORD ids[] = { IDS_TITLE_MARK, IDS_TITLE_SELECT, IDS_TITLE_SCROLL };
    struct console_window *window = console->window;
    const WCHAR *title = console->title ? console->title : L"";
    unsigned int i, len = 0, states = 0;
    WCHAR *text;

    if (window && windows_words())
    {
        if (window->in_selection) states |= window->marking ? 1 : 2;
        if (window->scrolling) states |= 4;
        window->title_states = states;
    }
    if (!states || !(text = malloc( (lstrlenW( title ) + 100) * sizeof(WCHAR) )))
    {
        SetWindowTextW( console->win, title );
        return;
    }
    for (i = 0; i < ARRAY_SIZE(ids); i++)
    {
        if (!(states & (1 << i))) continue;
        len += LoadStringW( GetModuleHandleW( NULL ), ids[i], text + len, 40 );
        text[len++] = ' ';
    }
    lstrcpyW( text + len, title );
    SetWindowTextW( console->win, text );
    free( text );
}

/* copies the current selection into the clipboard */
static void copy_selection( struct console *console )
{
    unsigned int w, h;
    WCHAR *p, *buf;
    HANDLE mem;

    w = abs( console->window->selection_start.X - console->window->selection_end.X ) + 1;
    h = abs( console->window->selection_start.Y - console->window->selection_end.Y ) + 1;

    if (!OpenClipboard( console->win )) return;
    EmptyClipboard();

    mem = GlobalAlloc( GMEM_MOVEABLE, (w + 2) * h * sizeof(WCHAR) );
    if (mem && (p = buf = GlobalLock( mem )))
    {
        BOOL wide = wide_cells( console );
        int x, y;
        COORD c;

        c.X = min( console->window->selection_start.X, console->window->selection_end.X );
        c.Y = min( console->window->selection_start.Y, console->window->selection_end.Y );

        for (y = c.Y; y < c.Y + h; y++)
        {
            WCHAR *end;

            end = p;
            for (x = c.X; x < c.X + w; x++)
            {
                /* the trailing half of a double-width character (wide_cells) */
                if (wide && (console->active->data[y * console->active->width + x].attr & COMMON_LVB_TRAILING_BYTE) &&
                    x > c.X) continue;
                *end++ = console->active->data[y * console->active->width + x].ch;
            }

            /* strip spaces from the end of the line */
            while (end > p && *(end - 1) == ' ')
                end--;
            if (y < c.Y + h - 1 && win4wine_external_shell()) *end++ = '\r';  /* as on Windows */
            *end = (y < c.Y + h - 1) ? '\n' : '\0';
            p = end + 1;
        }

        TRACE( "%s\n", debugstr_w( buf ));
        if (p - buf != (w + 2) * h)
        {
            HANDLE new_mem;
            new_mem = GlobalReAlloc( mem, (p - buf) * sizeof(WCHAR), GMEM_MOVEABLE );
            if (new_mem) mem = new_mem;
        }
        GlobalUnlock( mem );
        SetClipboardData( CF_UNICODETEXT, mem );
    }
    CloseClipboard();
}

/* The key events of a pasted character on Windows: with Shift where its key
 * needs it, and a line end is Enter once. */
static unsigned int pasted_char_input( WCHAR ch, INPUT_RECORD *ir )
{
    SHORT key = VkKeyScanW( ch );
    BYTE mods = HIBYTE( key );
    unsigned int i, count = 0;
    DWORD state = 0;
    WORD mod = 0;

    if (key == -1) key = mods = 0;
    /* what Windows' layouts say, not all of Wine's */
    if (ch == '\n') key = MAKEWORD( VK_RETURN, mods = 2 );
    if (ch == 3) key = MAKEWORD( VK_CANCEL, mods = 0 );
    if ((mods & 6) == 6)
    {
        mod = VK_MENU;
        state = LEFT_CTRL_PRESSED | RIGHT_ALT_PRESSED;
    }
    else if (mods & 1) mod = VK_SHIFT;
    else if (mods & 2) state = LEFT_CTRL_PRESSED;
    if (mods & 1) state |= SHIFT_PRESSED;

    memset( ir, 0, 4 * sizeof(*ir) );
    for (i = 0; i < 4; i++)
    {
        BOOL modifier = i == 0 || i == 3;
        KEY_EVENT_RECORD *event = &ir[count].Event.KeyEvent;

        if (modifier && !mod) continue;
        ir[count++].EventType = KEY_EVENT;
        event->bKeyDown = i < 2;
        event->wRepeatCount = 1;
        event->wVirtualKeyCode = modifier ? mod : LOBYTE( key );
        event->wVirtualScanCode = event->wVirtualKeyCode ? MapVirtualKeyW( event->wVirtualKeyCode, MAPVK_VK_TO_VSC ) : 0;
        if (event->wVirtualKeyCode == VK_CANCEL) event->wVirtualScanCode = 0x46;
        event->uChar.UnicodeChar = modifier ? 0 : ch;
        event->dwControlKeyState = i < 3 ? state : 0;
    }
    return count;
}

static void paste_text( struct console *console, const WCHAR *text, unsigned int len )
{
    INPUT_RECORD ir[4];
    unsigned int i;

    len = wcsnlen( text, len );
    if (len > 1 && text[len - 1] == '\n' && text[len - 2] == '\r') len--;
    for (i = 0; i < len; i++)
    {
        if (text[i] == '\n' && i && text[i - 1] == '\r') continue;
        write_console_input( console, ir, pasted_char_input( text[i], ir ), i == len - 1 );
    }
}

static void paste_clipboard( struct console *console )
{
    WCHAR *ptr;
    HANDLE h;

    if (!OpenClipboard( console->win )) return;
    h = GetClipboardData( CF_UNICODETEXT );
    if (h && (ptr = GlobalLock( h )))
    {
        unsigned int i, len = GlobalSize(h) / sizeof(WCHAR);
        INPUT_RECORD ir[2];
        SHORT sh;

        if (win4wine_external_shell())
        {
            paste_text( console, ptr, len );
            len = 0;
        }

        ir[0].EventType = KEY_EVENT;
        ir[0].Event.KeyEvent.wRepeatCount = 0;
        ir[0].Event.KeyEvent.dwControlKeyState = 0;
        ir[0].Event.KeyEvent.bKeyDown = TRUE;

        /* generate the corresponding input records */
        for (i = 0; i < len; i++)
        {
            /* FIXME: the modifying keys are not generated (shift, ctrl...) */
            sh = VkKeyScanW( ptr[i] );
            ir[0].Event.KeyEvent.wVirtualKeyCode   = LOBYTE(sh);
            ir[0].Event.KeyEvent.wVirtualScanCode  = MapVirtualKeyW( LOBYTE(sh), 0 );
            ir[0].Event.KeyEvent.uChar.UnicodeChar = ptr[i];

            ir[1] = ir[0];
            ir[1].Event.KeyEvent.bKeyDown = FALSE;

            write_console_input( console, ir, 2, i == len - 1 );
        }
        GlobalUnlock( h );
    }

    CloseClipboard();
}

/* handle keys while selecting an area */
static void handle_selection_key( struct console *console, BOOL down, WPARAM wparam, LPARAM lparam )
{
    BYTE key_state[256];
    COORD c1, c2;
    DWORD state;

    if (!down) return;
    state = get_ctrl_state( key_state ) & ~(CAPSLOCK_ON|NUMLOCK_ON|SCROLLLOCK_ON);

    switch (state)
    {
    case 0:
        switch (wparam)
        {
        case VK_RETURN:
            console->window->in_selection = FALSE;
            update_selection( console, 0 );
            copy_selection( console );
            return;
        case VK_RIGHT:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c1.X++; c2.X++;
            move_selection( console, c1, c2 );
            return;
        case VK_LEFT:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c1.X--; c2.X--;
            move_selection( console, c1, c2 );
            return;
        case VK_UP:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c1.Y--; c2.Y--;
            move_selection( console, c1, c2 );
            return;
        case VK_DOWN:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c1.Y++; c2.Y++;
            move_selection( console, c1, c2 );
            return;
        }
        break;
    case SHIFT_PRESSED:
        switch (wparam)
        {
        case VK_RIGHT:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c2.X++;
            move_selection( console, c1, c2 );
            return;
        case VK_LEFT:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c2.X--;
            move_selection( console, c1, c2 );
            return;
        case VK_UP:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c2.Y--;
            move_selection( console, c1, c2 );
            return;
        case VK_DOWN:
            c1 = console->window->selection_start;
            c2 = console->window->selection_end;
            c2.Y++;
            move_selection( console, c1, c2 );
            return;
        }
        break;
    }

    if (wparam < VK_SPACE && !(wparam == VK_ESCAPE && win4wine_external_shell()))  /* Shift, Alt, Ctrl, Num Lock etc. */
        return;
    if (console->window->marking && wparam != VK_ESCAPE && win4wine_external_shell()) return;

    update_selection( console, 0 );
    console->window->in_selection = FALSE;
}

/* generate input_record from windows WM_KEYUP/WM_KEYDOWN messages */
static void record_key_input( struct console *console, BOOL down, WPARAM wparam, LPARAM lparam )
{
    static WCHAR last; /* keep last char seen as feed for key up message */
    BYTE key_state[256];
    INPUT_RECORD ir;
    WCHAR buf[2];

    ir.EventType = KEY_EVENT;
    ir.Event.KeyEvent.bKeyDown          = down;
    ir.Event.KeyEvent.wRepeatCount      = LOWORD(lparam);
    ir.Event.KeyEvent.wVirtualKeyCode   = wparam;
    ir.Event.KeyEvent.wVirtualScanCode  = HIWORD(lparam) & 0xFF;
    ir.Event.KeyEvent.uChar.UnicodeChar = 0;
    ir.Event.KeyEvent.dwControlKeyState = get_ctrl_state( key_state );
    if (lparam & (1u << 24)) ir.Event.KeyEvent.dwControlKeyState |= ENHANCED_KEY;

    if (down)
    {
        switch (ToUnicode(wparam, HIWORD(lparam), key_state, buf, 2, 0))
        {
        case 2:
            /* FIXME: should generate two events */
            /* fall through */
        case 1:
            last = buf[0];
            break;
        default:
            last = 0;
            break;
        }
    }
    ir.Event.KeyEvent.uChar.UnicodeChar = last;
    if (!down) last = 0; /* FIXME: buggy HACK  */

    write_console_input( console, &ir, 1, TRUE );
}

/* generate input_record from WM_CHAR message. */
static void record_char_input( struct console *console, WCHAR ch, LPARAM lparam )
{
    INPUT_RECORD ir;
    SHORT sh = VkKeyScanW( ch );

    /* Characters that no key gives, such as those an IME commits, still
     * reach the reader (external shell only). */
    if (sh == ~0)
    {
        if (!win4wine_external_shell()) return;
        sh = 0;
    }
    ir.EventType = KEY_EVENT;
    ir.Event.KeyEvent.bKeyDown          = TRUE;
    ir.Event.KeyEvent.wRepeatCount      = 0;
    ir.Event.KeyEvent.wVirtualKeyCode   = LOBYTE(sh);
    ir.Event.KeyEvent.wVirtualScanCode  = MapVirtualKeyW( LOBYTE(sh), 0 );
    ir.Event.KeyEvent.uChar.UnicodeChar = ch;
    ir.Event.KeyEvent.dwControlKeyState = 0;
    if (lparam & (1u << 24)) ir.Event.KeyEvent.dwControlKeyState |= ENHANCED_KEY;

    write_console_input( console, &ir, 1, TRUE );
}

static void record_mouse_input( struct console *console, COORD c, WPARAM wparam, DWORD event )
{
    BYTE key_state[256];
    INPUT_RECORD ir;

    /* MOUSE_EVENTs shouldn't be sent unless ENABLE_MOUSE_INPUT is active */
    if (!(console->mode & ENABLE_MOUSE_INPUT)) return;

    ir.EventType = MOUSE_EVENT;
    ir.Event.MouseEvent.dwMousePosition = c;
    ir.Event.MouseEvent.dwButtonState   = 0;
    if (wparam & MK_LBUTTON) ir.Event.MouseEvent.dwButtonState |= FROM_LEFT_1ST_BUTTON_PRESSED;
    if (wparam & MK_MBUTTON) ir.Event.MouseEvent.dwButtonState |= FROM_LEFT_2ND_BUTTON_PRESSED;
    if (wparam & MK_RBUTTON) ir.Event.MouseEvent.dwButtonState |= RIGHTMOST_BUTTON_PRESSED;
    if (wparam & MK_CONTROL) ir.Event.MouseEvent.dwButtonState |= LEFT_CTRL_PRESSED;
    if (wparam & MK_SHIFT)   ir.Event.MouseEvent.dwButtonState |= SHIFT_PRESSED;
    if (event == MOUSE_WHEELED) ir.Event.MouseEvent.dwButtonState |= wparam & 0xFFFF0000;
    ir.Event.MouseEvent.dwControlKeyState = get_ctrl_state( key_state );
    ir.Event.MouseEvent.dwEventFlags = event;

    write_console_input( console, &ir, 1, TRUE );
}

struct dialog_info
{
    struct console        *console;
    struct console_config  config;
    HWND                   dialog;      /* handle to active propsheet */
};

/* dialog proc for the option property sheet */
static INT_PTR WINAPI option_dialog_proc( HWND dialog, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct dialog_info *di;
    unsigned int idc;

    switch (msg)
    {
    case WM_INITDIALOG:
        di = (struct dialog_info *)((PROPSHEETPAGEA *)lparam)->lParam;
        di->dialog = dialog;
        SetWindowLongPtrW( dialog, DWLP_USER, (LONG_PTR)di );

        SendMessageW( GetDlgItem( dialog, IDC_OPT_HIST_SIZE_UD ), UDM_SETRANGE, 0, MAKELPARAM(500, 0) );

        if (di->config.cursor_size <= 25)       idc = IDC_OPT_CURSOR_SMALL;
        else if (di->config.cursor_size <= 50)  idc = IDC_OPT_CURSOR_MEDIUM;
        else                                    idc = IDC_OPT_CURSOR_LARGE;

        SendDlgItemMessageW( dialog, idc, BM_SETCHECK, BST_CHECKED, 0 );
        SetDlgItemInt( dialog, IDC_OPT_HIST_SIZE, di->config.history_size, FALSE );
        SendDlgItemMessageW( dialog, IDC_OPT_HIST_NODOUBLE, BM_SETCHECK,
                             (di->config.history_mode) ? BST_CHECKED : BST_UNCHECKED, 0 );
        SendDlgItemMessageW( dialog, IDC_OPT_INSERT_MODE, BM_SETCHECK,
                             (di->config.insert_mode) ? BST_CHECKED : BST_UNCHECKED, 0 );
        SendDlgItemMessageW( dialog, IDC_OPT_CONF_CTRL, BM_SETCHECK,
                             (di->config.menu_mask & MK_CONTROL) ? BST_CHECKED : BST_UNCHECKED, 0 );
        SendDlgItemMessageW( dialog, IDC_OPT_CONF_SHIFT, BM_SETCHECK,
                             (di->config.menu_mask & MK_SHIFT) ? BST_CHECKED : BST_UNCHECKED, 0 );
        SendDlgItemMessageW( dialog, IDC_OPT_QUICK_EDIT, BM_SETCHECK,
                             (di->config.quick_edit) ? BST_CHECKED : BST_UNCHECKED, 0 );
        return FALSE; /* because we set the focus */

    case WM_COMMAND:
        break;

    case WM_NOTIFY:
    {
        NMHDR *nmhdr = (NMHDR*)lparam;
        DWORD val;
        BOOL done;

        di = (struct dialog_info *)GetWindowLongPtrW( dialog, DWLP_USER );

        switch (nmhdr->code)
        {
        case PSN_SETACTIVE:
            /* needed in propsheet to keep properly the selected radio button
             * otherwise, the focus would be set to the first tab stop in the
             * propsheet, which would always activate the first radio button
             */
            if (IsDlgButtonChecked( dialog, IDC_OPT_CURSOR_SMALL ) == BST_CHECKED)
                idc = IDC_OPT_CURSOR_SMALL;
            else if (IsDlgButtonChecked( dialog, IDC_OPT_CURSOR_MEDIUM ) == BST_CHECKED)
                idc = IDC_OPT_CURSOR_MEDIUM;
            else
                idc = IDC_OPT_CURSOR_LARGE;
            PostMessageW( dialog, WM_NEXTDLGCTL, (WPARAM)GetDlgItem( dialog, idc ), TRUE );
            di->dialog = dialog;
            break;
        case PSN_APPLY:
            if (IsDlgButtonChecked( dialog, IDC_OPT_CURSOR_SMALL ) == BST_CHECKED) val = 25;
            else if (IsDlgButtonChecked( dialog, IDC_OPT_CURSOR_MEDIUM ) == BST_CHECKED) val = 50;
            else val = 100;
            di->config.cursor_size = val;

            val = GetDlgItemInt( dialog, IDC_OPT_HIST_SIZE, &done, FALSE );
            if (done) di->config.history_size = val;

            val = (IsDlgButtonChecked( dialog, IDC_OPT_HIST_NODOUBLE ) & BST_CHECKED) != 0;
            di->config.history_mode = val;

            val = (IsDlgButtonChecked( dialog, IDC_OPT_INSERT_MODE ) & BST_CHECKED) != 0;
            di->config.insert_mode = val;

            val = 0;
            if (IsDlgButtonChecked( dialog, IDC_OPT_CONF_CTRL ) & BST_CHECKED)  val |= MK_CONTROL;
            if (IsDlgButtonChecked( dialog, IDC_OPT_CONF_SHIFT ) & BST_CHECKED) val |= MK_SHIFT;
            di->config.menu_mask = val;

            val = (IsDlgButtonChecked( dialog, IDC_OPT_QUICK_EDIT ) & BST_CHECKED) != 0;
            di->config.quick_edit = val;

            SetWindowLongPtrW( dialog, DWLP_MSGRESULT, PSNRET_NOERROR );
            return TRUE;
        default:
            return FALSE;
        }
        break;
    }
    default:
        return FALSE;
    }
    return TRUE;
}

static COLORREF get_color( struct dialog_info *di, unsigned int idc )
{
    LONG_PTR index;

    index = GetWindowLongW(GetDlgItem( di->dialog, idc ), 0);
    return di->config.color_map[index];
}

/* window proc for font previewer in font property sheet */
static LRESULT WINAPI font_preview_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    switch (msg)
    {
    case WM_CREATE:
        SetWindowLongPtrW( hwnd, 0, 0 );
        break;

    case WM_GETFONT:
        return GetWindowLongPtrW( hwnd, 0 );

    case WM_SETFONT:
        SetWindowLongPtrW( hwnd, 0, wparam );
        if (LOWORD(lparam))
        {
            InvalidateRect( hwnd, NULL, TRUE );
            UpdateWindow( hwnd );
        }
        break;

    case WM_DESTROY:
        {
            HFONT font = (HFONT)GetWindowLongPtrW( hwnd, 0 );
            if (font) DeleteObject( font );
            break;
        }

    case WM_PAINT:
        {
            struct dialog_info *di;
            HFONT font, old_font;
            PAINTSTRUCT ps;

            di = (struct dialog_info *)GetWindowLongPtrW( GetParent( hwnd ), DWLP_USER );
            BeginPaint( hwnd, &ps );

            font = (HFONT)GetWindowLongPtrW( hwnd, 0 );
            if (font)
            {
                static const WCHAR ascii[] = L"ASCII: abcXYZ";
                COLORREF bkcolor;
                WCHAR buf[256];
                int len;

                old_font = SelectObject( ps.hdc, font );
                bkcolor = get_color( di, IDC_FNT_COLOR_BK );
                FillRect( ps.hdc, &ps.rcPaint, CreateSolidBrush( bkcolor ));
                SetBkColor( ps.hdc, bkcolor );
                SetTextColor( ps.hdc, get_color( di, IDC_FNT_COLOR_FG ));
                len = LoadStringW( GetModuleHandleW(NULL), IDS_FNT_PREVIEW, buf, ARRAY_SIZE(buf) );
                if (len) TextOutW( ps.hdc, 0, 0, buf, len );
                TextOutW( ps.hdc, 0, di->config.cell_height, ascii, ARRAY_SIZE(ascii) - 1 );
                SelectObject( ps.hdc, old_font );
            }
            EndPaint( hwnd, &ps );
            break;
        }

    default:
        return DefWindowProcW( hwnd, msg, wparam, lparam );
    }
    return 0;
}

/* window proc for color previewer */
static LRESULT WINAPI color_preview_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    switch (msg)
    {
    case WM_PAINT:
        {
            struct dialog_info *di;
            PAINTSTRUCT ps;
            RECT client, r;
            int i, step;
            HBRUSH brush;

            BeginPaint( hwnd, &ps );
            GetClientRect( hwnd, &client );
            step = client.right / 8;

            di = (struct dialog_info *)GetWindowLongPtrW( GetParent(hwnd), DWLP_USER );

            for (i = 0; i < 16; i++)
            {
                r.top = (i / 8) * (client.bottom / 2);
                r.bottom = r.top + client.bottom / 2;
                r.left = (i & 7) * step;
                r.right = r.left + step;
                brush = CreateSolidBrush( di->config.color_map[i] );
                FillRect( ps.hdc, &r, brush );
                DeleteObject( brush );
                if (GetWindowLongW( hwnd, 0 ) == i)
                {
                    HPEN old_pen;
                    int i = 2;

                    old_pen = SelectObject( ps.hdc, GetStockObject( WHITE_PEN ));
                    r.right--; r.bottom--;
                    for (;;)
                    {
                        MoveToEx( ps.hdc, r.left, r.bottom, NULL );
                        LineTo( ps.hdc, r.left, r.top );
                        LineTo( ps.hdc, r.right, r.top );
                        SelectObject( ps.hdc, GetStockObject( BLACK_PEN ));
                        LineTo( ps.hdc, r.right, r.bottom );
                        LineTo( ps.hdc, r.left, r.bottom );
                        if (--i == 0) break;
                        r.left++; r.top++; r.right--; r.bottom--;
                        SelectObject( ps.hdc, GetStockObject( WHITE_PEN ));
                    }
                    SelectObject( ps.hdc, old_pen );
                }
            }
            EndPaint( hwnd, &ps );
            break;
        }

    case WM_LBUTTONDOWN:
        {
            int i, step;
            RECT client;

            GetClientRect( hwnd, &client );
            step = client.right / 8;
            i = (HIWORD(lparam) >= client.bottom / 2) ? 8 : 0;
            i += LOWORD(lparam) / step;
            SetWindowLongW( hwnd, 0, i );
            InvalidateRect( GetDlgItem( GetParent( hwnd ), IDC_FNT_PREVIEW ), NULL, FALSE );
            InvalidateRect( hwnd, NULL, FALSE );
            break;
        }

    default:
        return DefWindowProcW( hwnd, msg, wparam, lparam );
    }
    return 0;
}

static BOOL select_font( struct dialog_info *di )
{
    int font_idx, size_idx;
    WCHAR face_name[LF_FACESIZE], height_buf[4];
    size_t len;
    unsigned int font_height;
    LOGFONTW lf;
    HFONT font, old_font;
    DWORD_PTR args[2];
    WCHAR buf[256];
    WCHAR fmt[128];

    font_idx = SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_FONT, LB_GETCURSEL, 0, 0 );
    size_idx = SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_SIZE, LB_GETCURSEL, 0, 0 );

    if (font_idx < 0 || size_idx < 0)
        return FALSE;

    len = SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_FONT, LB_GETTEXT, font_idx, (LPARAM)&face_name );
    SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_SIZE, LB_GETTEXT, size_idx, (LPARAM)&height_buf );
    font_height = _wtoi( height_buf );

    fill_logfont( &lf, face_name, len * sizeof(WCHAR), font_height, FW_NORMAL );
    font = select_font_config( &di->config, di->console->output_cp, di->console->win, &lf );
    if (!font) return FALSE;

    if (di->config.cell_height != font_height)
        TRACE( "mismatched heights (%u<>%u)\n", di->config.cell_height, font_height );

    old_font = (HFONT)SendDlgItemMessageW( di->dialog, IDC_FNT_PREVIEW, WM_GETFONT, 0, 0 );
    SendDlgItemMessageW( di->dialog, IDC_FNT_PREVIEW, WM_SETFONT, (WPARAM)font, TRUE );
    if (old_font) DeleteObject( old_font );

    LoadStringW( GetModuleHandleW(NULL), IDS_FNT_DISPLAY, fmt, ARRAY_SIZE(fmt) );
    args[0] = di->config.cell_width;
    args[1] = di->config.cell_height;
    FormatMessageW( FORMAT_MESSAGE_FROM_STRING|FORMAT_MESSAGE_ARGUMENT_ARRAY,
                    fmt, 0, 0, buf, ARRAY_SIZE(buf), (va_list *)args );

    SendDlgItemMessageW( di->dialog, IDC_FNT_FONT_INFO, WM_SETTEXT, 0, (LPARAM)buf );
    return TRUE;
}

static BOOL fill_list_size( struct dialog_info *di, BOOL init )
{
    if (init)
    {
        static const int sizes[] = {8,9,10,11,12,14,16,18,20,22,24,26,28,36,48,72};
        unsigned int i, idx = 4;
        WCHAR buf[4];

        for (i = 0; i < ARRAY_SIZE(sizes); i++)
        {
            wsprintfW( buf, L"%u", sizes[i] );
            SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_SIZE, LB_INSERTSTRING, -1, (LPARAM)buf );

            if (di->config.cell_height == sizes[i]) idx = i;
        }

        SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_SIZE, LB_SETCURSEL, idx, 0 );
    }

    select_font( di );

    return TRUE;
}

static int CALLBACK enum_list_font_proc( const LOGFONTW *lf, const TEXTMETRICW *tm,
                                         DWORD font_type, LPARAM lparam )
{
    struct dialog_info *di = (struct dialog_info *)lparam;

    TRACE( "%s\n", debugstr_logfont( lf, font_type ));

    if (validate_font( di->console, lf, NULL, 0, NULL ))
        SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_FONT, LB_ADDSTRING, 0, (LPARAM)lf->lfFaceName );

    return 1;
}

static BOOL fill_list_font( struct dialog_info *di )
{
    LOGFONTW lf;

    memset( &lf, 0, sizeof(lf) );
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfFaceName[0] = 0;
    lf.lfPitchAndFamily = FIXED_PITCH | FF_MODERN;

    EnumFontFamiliesExW( di->console->window->mem_dc, &lf, enum_list_font_proc, (LPARAM)di, 0 );

    if (SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_FONT, LB_SELECTSTRING,
                             -1, (LPARAM)di->config.face_name ) == LB_ERR)
        SendDlgItemMessageW( di->dialog, IDC_FNT_LIST_FONT, LB_SETCURSEL, 0, 0 );

    fill_list_size( di, TRUE );

    return TRUE;
}

/* dialog proc for the font property sheet */
static INT_PTR WINAPI font_dialog_proc( HWND dialog, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct dialog_info *di;

    switch (msg)
    {
    case WM_INITDIALOG:
        di = (struct dialog_info *)((PROPSHEETPAGEA*)lparam)->lParam;
        di->dialog = dialog;
        SetWindowLongPtrW( dialog, DWLP_USER, (DWORD_PTR)di );
        /* use default system font until user-selected font is applied */
        SendDlgItemMessageW( dialog, IDC_FNT_PREVIEW, WM_SETFONT, 0, 0 );
        fill_list_font( di );
        SetWindowLongW( GetDlgItem( dialog, IDC_FNT_COLOR_BK ), 0, (di->config.attr >> 4) & 0x0F );
        SetWindowLongW( GetDlgItem( dialog, IDC_FNT_COLOR_FG ), 0, di->config.attr & 0x0F );
        break;

    case WM_COMMAND:
        di = (struct dialog_info *)GetWindowLongPtrW( dialog, DWLP_USER );
        switch (LOWORD(wparam))
        {
        case IDC_FNT_LIST_FONT:
            if (HIWORD(wparam) == LBN_SELCHANGE)
                fill_list_size( di, FALSE );
            break;
        case IDC_FNT_LIST_SIZE:
            if (HIWORD(wparam) == LBN_SELCHANGE)
                select_font( di );
            break;
        }
        break;

    case WM_NOTIFY:
        {
            NMHDR *nmhdr = (NMHDR*)lparam;
            DWORD val;

            di = (struct dialog_info*)GetWindowLongPtrW( dialog, DWLP_USER );
            switch (nmhdr->code)
            {
            case PSN_SETACTIVE:
                di->dialog = dialog;
                break;
            case PSN_APPLY:
                val = (GetWindowLongW( GetDlgItem( dialog, IDC_FNT_COLOR_BK ), 0 ) << 4) |
                    GetWindowLongW( GetDlgItem( dialog, IDC_FNT_COLOR_FG ), 0 );
                di->config.attr = val;
                SetWindowLongPtrW( dialog, DWLP_MSGRESULT, PSNRET_NOERROR );
                return TRUE;
            default:
                return FALSE;
            }
            break;
        }
    default:
        return FALSE;
    }
    return TRUE;
}

/* dialog proc for the config property sheet */
static INT_PTR WINAPI config_dialog_proc( HWND dialog, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct dialog_info *di;
    int max_ud = 2000;

    switch (msg)
    {
    case WM_INITDIALOG:
        di = (struct dialog_info *)((PROPSHEETPAGEA*)lparam)->lParam;
        di->dialog = dialog;

        SetWindowLongPtrW( dialog, DWLP_USER, (DWORD_PTR)di );
        SetDlgItemInt( dialog, IDC_CNF_SB_WIDTH,   di->config.sb_width,   FALSE );
        SetDlgItemInt( dialog, IDC_CNF_SB_HEIGHT,  di->config.sb_height,  FALSE );
        SetDlgItemInt( dialog, IDC_CNF_WIN_WIDTH,  di->config.win_width,  FALSE );
        SetDlgItemInt( dialog, IDC_CNF_WIN_HEIGHT, di->config.win_height, FALSE );

        SendMessageW( GetDlgItem(dialog, IDC_CNF_WIN_HEIGHT_UD), UDM_SETRANGE, 0, MAKELPARAM(max_ud, 0));
        SendMessageW( GetDlgItem(dialog, IDC_CNF_WIN_WIDTH_UD),  UDM_SETRANGE, 0, MAKELPARAM(max_ud, 0));
        SendMessageW( GetDlgItem(dialog, IDC_CNF_SB_HEIGHT_UD),  UDM_SETRANGE, 0, MAKELPARAM(max_ud, 0));
        SendMessageW( GetDlgItem(dialog, IDC_CNF_SB_WIDTH_UD),   UDM_SETRANGE, 0, MAKELPARAM(max_ud, 0));

        SendDlgItemMessageW( dialog, IDC_CNF_CLOSE_EXIT, BM_SETCHECK, di->config.close_on_exit ? BST_CHECKED : BST_UNCHECKED, 0 );

        SendDlgItemMessageW( dialog, IDC_CNF_EDITION_MODE, CB_ADDSTRING, 0, (LPARAM)L"Win32" );
        SendDlgItemMessageW( dialog, IDC_CNF_EDITION_MODE, CB_ADDSTRING, 0, (LPARAM)L"Emacs" );
        SendDlgItemMessageW( dialog, IDC_CNF_EDITION_MODE, CB_SETCURSEL, di->config.edition_mode, 0 );
        break;

    case WM_NOTIFY:
        {
            NMHDR *nmhdr = (NMHDR*)lparam;
            int win_w, win_h, sb_w, sb_h;
            BOOL st1, st2;
            DWORD val;

            di = (struct dialog_info *)GetWindowLongPtrW( dialog, DWLP_USER );
            switch (nmhdr->code)
            {
            case PSN_SETACTIVE:
                di->dialog = dialog;
                break;
            case PSN_APPLY:
                sb_w = GetDlgItemInt( dialog, IDC_CNF_SB_WIDTH,  &st1, FALSE );
                sb_h = GetDlgItemInt( dialog, IDC_CNF_SB_HEIGHT, &st2, FALSE );
                if (!st1 || ! st2)
                {
                    SetWindowLongPtrW( dialog, DWLP_MSGRESULT, PSNRET_INVALID );
                    return TRUE;
                }
                win_w = GetDlgItemInt( dialog, IDC_CNF_WIN_WIDTH,  &st1, FALSE );
                win_h = GetDlgItemInt( dialog, IDC_CNF_WIN_HEIGHT, &st2, FALSE );
                if (!st1 || !st2)
                {
                    SetWindowLongPtrW( dialog, DWLP_MSGRESULT, PSNRET_INVALID );
                    return TRUE;
                }
                if (win_w > sb_w || win_h > sb_h)
                {
                    WCHAR cap[256];
                    WCHAR txt[256];

                    LoadStringW( GetModuleHandleW(NULL), IDS_DLG_TIT_ERROR, cap, ARRAY_SIZE(cap) );
                    LoadStringW( GetModuleHandleW(NULL), IDS_DLG_ERR_SBWINSIZE, txt, ARRAY_SIZE(txt) );

                    MessageBoxW( dialog, txt, cap, MB_OK );
                    SetWindowLongPtrW( dialog, DWLP_MSGRESULT, PSNRET_INVALID );
                    return TRUE;
                }
                di->config.win_width  = win_w;
                di->config.win_height = win_h;
                di->config.sb_width  = sb_w;
                di->config.sb_height = sb_h;

                val = (IsDlgButtonChecked( dialog, IDC_CNF_CLOSE_EXIT ) & BST_CHECKED) != 0;
                di->config.close_on_exit = val;

                di->config.edition_mode = SendDlgItemMessageW( dialog, IDC_CNF_EDITION_MODE,
                                                               CB_GETCURSEL, 0, 0 );
                SetWindowLongPtrW( dialog, DWLP_MSGRESULT, PSNRET_NOERROR );
                return TRUE;
            default:
                return FALSE;
            }
            break;
        }
    default:
        return FALSE;
    }
    return TRUE;
}

static void apply_config( struct console *console, const struct console_config *config )
{
    if (console->active->width != config->sb_width || console->active->height != config->sb_height)
        change_screen_buffer_size( console->active, config->sb_width, config->sb_height );

    console->window->menu_mask     = config->menu_mask;
    console->window->quick_edit    = config->quick_edit;
    console->window->close_on_exit = config->close_on_exit;
    console->window->history_buffers = config->history_buffers;
    console->window->fixed_pos     = config->fixed_pos;

    console->edition_mode = config->edition_mode;
    console->history_mode = config->history_mode;

    if (console->history_size != config->history_size)
    {
        struct history_line **mem = NULL;
        int i, delta;

        if (config->history_size && (mem = malloc( config->history_size * sizeof(*mem) )))
        {
            memset( mem, 0, config->history_size * sizeof(*mem) );

            delta = (console->history_index > config->history_size)
                ? (console->history_index - config->history_size) : 0;

            for (i = delta; i < console->history_index; i++)
            {
                mem[i - delta] = console->history[i];
                console->history[i] = NULL;
            }
            console->history_index -= delta;

            for (i = 0; i < console->history_size; i++)
                free( console->history[i] );
            free( console->history );
            console->history = mem;
            console->history_size = config->history_size;
        }
    }

    if (config->insert_mode)
        console->mode |= ENABLE_INSERT_MODE|ENABLE_EXTENDED_FLAGS;
    else
        console->mode &= ~ENABLE_INSERT_MODE;

    console->active->cursor_size = config->cursor_size;
    console->active->cursor_visible = config->cursor_visible;
    console->active->attr = config->attr;
    console->active->popup_attr = config->popup_attr;
    console->active->win.left   = config->win_pos.X;
    console->active->win.top    = config->win_pos.Y;
    console->active->win.right  = config->win_pos.X + config->win_width - 1;
    console->active->win.bottom = config->win_pos.Y + config->win_height - 1;
    memcpy( console->active->color_map, config->color_map, sizeof(config->color_map) );

    if (console->active->font.width != config->cell_width ||
        console->active->font.height != config->cell_height ||
        console->active->font.weight != config->font_weight ||
        console->active->font.pitch_family != config->font_pitch_family ||
        console->active->font.face_len != wcslen( config->face_name ) ||
        memcmp( console->active->font.face_name, config->face_name,
                console->active->font.face_len * sizeof(WCHAR) ))
    {
        update_console_font( console, config->face_name, wcslen(config->face_name) * sizeof(WCHAR),
                             config->cell_height, config->cell_width, config->font_weight );
    }

    update_window( console );

    notify_screen_buffer_size( console->active );
}

static void current_config( struct console *console, struct console_config *config )
{
    size_t len;

    config->menu_mask     = console->window->menu_mask;
    config->quick_edit    = console->window->quick_edit;
    config->close_on_exit = console->window->close_on_exit;
    config->history_buffers = console->window->history_buffers;
    config->fixed_pos     = console->window->fixed_pos;

    config->edition_mode = console->edition_mode;
    config->history_mode = console->history_mode;
    config->history_size = console->history_size;

    config->insert_mode = (console->mode & (ENABLE_INSERT_MODE|ENABLE_EXTENDED_FLAGS)) ==
        (ENABLE_INSERT_MODE|ENABLE_EXTENDED_FLAGS);

    config->cursor_size = console->active->cursor_size;
    config->cursor_visible = console->active->cursor_visible;
    config->attr = console->active->attr;
    config->popup_attr = console->active->popup_attr;
    memcpy( config->color_map, console->active->color_map, sizeof(config->color_map) );

    config->cell_width  = console->active->font.width;
    config->cell_height = console->active->font.height;
    config->font_weight = console->active->font.weight;
    config->font_pitch_family = console->active->font.pitch_family;
    len = min( ARRAY_SIZE(config->face_name) - 1, console->active->font.face_len );
    if (len) memcpy( config->face_name, console->active->font.face_name, len * sizeof(WCHAR) );
    config->face_name[len] = 0;

    config->sb_width  = console->active->width;
    config->sb_height = console->active->height;

    config->win_width  = console->active->win.right - console->active->win.left + 1;
    config->win_height = console->active->win.bottom - console->active->win.top + 1;
    config->win_pos.X  = console->active->win.left;
    config->win_pos.Y  = console->active->win.top;
}

/* run the dialog box to set up the console options */
static BOOL config_dialog( struct console *console, BOOL current )
{
    struct console_config prev_config;
    struct dialog_info di;
    PROPSHEETHEADERW header;
    HPROPSHEETPAGE pages[3];
    PROPSHEETPAGEW psp;
    WNDCLASSW wndclass;
    WCHAR buff[256];

    InitCommonControls();

    memset( &di, 0, sizeof(di) );
    di.console = console;

    if (current)
        current_config( console, &di.config );
    else
        load_config( NULL, NULL, NULL, &di.config );

    prev_config = di.config;

    wndclass.style         = 0;
    wndclass.lpfnWndProc   = font_preview_proc;
    wndclass.cbClsExtra    = 0;
    wndclass.cbWndExtra    = sizeof(HFONT);
    wndclass.hInstance     = GetModuleHandleW( NULL );
    wndclass.hIcon         = 0;
    wndclass.hCursor       = LoadCursorW( 0, (const WCHAR *)IDC_ARROW );
    wndclass.hbrBackground = GetStockObject( BLACK_BRUSH );
    wndclass.lpszMenuName  = NULL;
    wndclass.lpszClassName = L"WineConFontPreview";
    RegisterClassW( &wndclass );

    wndclass.style         = 0;
    wndclass.lpfnWndProc   = color_preview_proc;
    wndclass.cbClsExtra    = 0;
    wndclass.cbWndExtra    = sizeof(DWORD);
    wndclass.hInstance     = GetModuleHandleW( NULL );
    wndclass.hIcon         = 0;
    wndclass.hCursor       = LoadCursorW( 0, (const WCHAR *)IDC_ARROW );
    wndclass.hbrBackground = GetStockObject( BLACK_BRUSH );
    wndclass.lpszMenuName  = NULL;
    wndclass.lpszClassName = L"WineConColorPreview";
    RegisterClassW( &wndclass );

    memset( &psp, 0, sizeof(psp) );
    psp.dwSize = sizeof(psp);
    psp.dwFlags = 0;
    psp.hInstance = wndclass.hInstance;
    psp.lParam = (LPARAM)&di;

    psp.pszTemplate = MAKEINTRESOURCEW(IDD_OPTION);
    psp.pfnDlgProc = option_dialog_proc;
    pages[0] = CreatePropertySheetPageW( &psp );

    psp.pszTemplate = MAKEINTRESOURCEW(IDD_FONT);
    psp.pfnDlgProc = font_dialog_proc;
    pages[1] = CreatePropertySheetPageW( &psp );

    psp.pszTemplate = MAKEINTRESOURCEW(IDD_CONFIG);
    psp.pfnDlgProc = config_dialog_proc;
    pages[2] = CreatePropertySheetPageW( &psp );

    memset( &header, 0, sizeof(header) );
    header.dwSize = sizeof(header);

    if (!LoadStringW( GetModuleHandleW( NULL ),
                      current ? IDS_DLG_TIT_CURRENT : IDS_DLG_TIT_DEFAULT,
                      buff, ARRAY_SIZE(buff) ))
        wcscpy( buff, L"Setup" );

    header.pszCaption = buff;
    header.nPages     = 3;
    header.hwndParent = console->win;
    header.phpage     = pages;
    header.dwFlags    = PSH_NOAPPLYNOW;
    if (PropertySheetW( &header ) < 1)
        return TRUE;

    if (!memcmp( &prev_config, &di.config, sizeof(prev_config) ))
        return TRUE;

    TRACE( "%s\n", debugstr_config(&di.config) );

    if (current)
    {
        apply_config( console, &di.config );
        update_window( di.console );
    }

    save_config( current ? console->window->config_key : NULL, &di.config );

    return TRUE;
}

/* What Windows' property sheet gets and gives back, in a section: programs/rundll32 */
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

#define WM_CONSOLE_PROPERTIES_START  (WM_USER + 200)
#define WM_CONSOLE_PROPERTIES_UPDATE (WM_USER + 201)
#define WM_CONSOLE_PROPERTIES_END    (WM_USER + 202)

/* the Japanese raster font, as it is called on Windows: map_raster_font */
static void unmap_raster_font( struct console_config *config )
{
    if (GetOEMCP() != 932 || !config->cell_width || 2 * config->cell_width >= config->cell_height) return;
    if (wcscmp( config->face_name, ms_gothicW ) && wcsicmp( config->face_name, L"MS Gothic" )) return;
    wcscpy( config->face_name, L"Terminal" );
    config->font_pitch_family = FF_MODERN;
}

/* The property sheet reads Defaults from the registry itself. Write the font
 * there as Windows does: pixels, no width for a TrueType font (with one that is
 * none of the font's sizes, the sheet of Windows 7 has no font selected). Values
 * that are missing get those in use: the sheet has others of its own for them. */
static void prepare_defaults(void)
{
    struct console_config config;
    unsigned int i;
    DWORD size;
    HKEY key;

    load_config( NULL, NULL, NULL, &config );
    if (RegOpenKeyExW( HKEY_CURRENT_USER, L"Console", 0, KEY_READ | KEY_WRITE, &key )) return;
    {
        const struct { const WCHAR *name; DWORD value; } values[] =
        {
            { L"CursorSize", config.cursor_size },
            { L"HistoryBufferSize", config.history_size },
            { L"HistoryNoDup", config.history_mode },
            { L"InsertMode", config.insert_mode },
            { L"NumberOfHistoryBuffers", config.history_buffers },
            { L"PopupColors", config.popup_attr },
            { L"QuickEdit", config.quick_edit },
            { L"ScreenBufferSize", MAKELONG( config.sb_width, config.sb_height ) },
            { L"ScreenColors", config.attr },
            { L"WindowSize", MAKELONG( config.win_width, config.win_height ) },
        };
        for (i = 0; i < ARRAY_SIZE(values); i++)
            if (RegQueryValueExW( key, values[i].name, NULL, NULL, NULL, NULL ) == ERROR_FILE_NOT_FOUND)
                RegSetValueExW( key, values[i].name, 0, REG_DWORD, (const BYTE *)&values[i].value, sizeof(DWORD) );
    }

    unmap_raster_font( &config );
    if (!config.face_name[0])
    {
        RegCloseKey( key );
        return;
    }
    if (config.font_pitch_family & TMPF_TRUETYPE) config.cell_width = 0;
    size = MAKELONG( config.cell_width, config.cell_height );
    RegSetValueExW( key, L"FaceName", 0, REG_SZ, (BYTE *)config.face_name,
                    (wcslen( config.face_name ) + 1) * sizeof(WCHAR) );
    RegSetValueExW( key, L"FontFamily", 0, REG_DWORD, (BYTE *)&config.font_pitch_family, sizeof(DWORD) );
    RegSetValueExW( key, L"FontSize", 0, REG_DWORD, (BYTE *)&size, sizeof(size) );
    RegSetValueExW( key, L"Win4WineFontPixels", 0, REG_DWORD, (BYTE *)&size, sizeof(size) );
    RegCloseKey( key );
}

static HANDLE create_console_state( struct console *console )
{
    const WCHAR *title = console->window->original_title ? console->window->original_title : L"";
    size_t len, size;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    struct console_config config;
    struct console_state *state;
    WCHAR name[MAX_PATH];
    HANDLE section;
    RECT rect;

    /* Windows shows a shortcut's name; ReactOS makes the registry key of it */
    if (console->window->link && win4wine_shell() != WIN4WINE_SHELL_REACTOS)
    {
        STARTUPINFOW si = { .dwFlags = STARTF_TITLEISLINKNAME, .lpTitle = console->window->link };
        get_startup_title( &si, name, ARRAY_SIZE(name) );
        title = name;
    }
    len  = wcslen( title );
    size = offsetof( struct console_state, title[len + 1] );
    if (!(section = CreateFileMappingW( INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, size, NULL ))) return NULL;
    if (!(state = MapViewOfFile( section, FILE_MAP_ALL_ACCESS, 0, 0, 0 )))
    {
        CloseHandle( section );
        return NULL;
    }

    current_config( console, &config );
    GetWindowRect( console->win, &rect );
    unmap_raster_font( &config );

    state->size            = size;
    state->buffer_size.X   = config.sb_width;
    state->buffer_size.Y   = config.sb_height;
    state->window_size.X   = config.win_width;
    state->window_size.Y   = config.win_height;
    state->window_pos.x    = rect.left;
    state->window_pos.y    = rect.top;
    state->font_size.X     = config.cell_width;
    state->font_size.Y     = config.cell_height;
    state->font_family     = config.font_pitch_family;
    state->font_weight     = config.font_weight;
    state->cursor_size     = config.cursor_size;
    state->quick_edit      = !!config.quick_edit;
    state->auto_position   = !config.fixed_pos;
    state->insert_mode     = !!config.insert_mode;
    state->screen_attr     = config.attr & 0xff;
    state->popup_attr      = config.popup_attr & 0xff;
    state->history_no_dup  = !!config.history_mode;
    state->history_size    = config.history_size;
    state->history_buffers = config.history_buffers;
    state->code_page       = console->output_cp;
    state->window          = HandleToULong( console->win );
    wcscpy( state->face_name, config.face_name );
    memcpy( state->color_table, config.color_map, sizeof(state->color_table) );
    memcpy( state->title, title, (len + 1) * sizeof(WCHAR) );
    UnmapViewOfFile( state );
    return section;
}

/* The property sheet writes the registry itself, and the font's size in pixels,
 * where this program's own values are for 96 DPI. So that load_registry_key can
 * tell them apart, note the size if the sheet wrote the key. */
static void mark_font_size( struct console *console, BOOL before )
{
    struct console_window *window = console->window;
    DWORD val, count = sizeof(val);
    HKEY key, app_key;
    FILETIME written;

    if (before) memset( &window->properties_written, 0, sizeof(window->properties_written) );
    if (RegOpenKeyExW( HKEY_CURRENT_USER, L"Console", 0, KEY_READ | KEY_WRITE, &key )) return;
    if (!window->properties_defaults)
    {
        const WCHAR *name = window->sheet_key ? window->sheet_key : window->config_key;
        LSTATUS err = name ? RegOpenKeyExW( key, name, 0, KEY_READ | KEY_WRITE, &app_key ) : ERROR_FILE_NOT_FOUND;
        RegCloseKey( key );
        if (err) return;
        key = app_key;
    }
    if (!RegQueryInfoKeyW( key, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &written ))
    {
        if (before) window->properties_written = written;
        else if (CompareFileTime( &written, &window->properties_written ) &&
                 !RegQueryValueExW( key, L"FontSize", 0, NULL, (BYTE *)&val, &count ))
            RegSetValueExW( key, L"Win4WineFontPixels", 0, REG_DWORD, (BYTE *)&val, sizeof(val) );
    }
    RegCloseKey( key );
}

/* Properties and Defaults with the property sheet of the shell's Windows, in a
 * process of its own: the console goes on meanwhile, and console.dll is 32-bit
 * but for Windows 7's. FALSE if the prefix does not have the DLL. */
static BOOL open_properties( struct console *console, BOOL current )
{
    struct console_window *window = console->window;
    STARTUPINFOEXW si = {{ sizeof(si) }};
    WCHAR dir[MAX_PATH], path[MAX_PATH], cmdline[MAX_PATH + 64];
    PROCESS_INFORMATION pi;
    HANDLE section = NULL;
    SIZE_T size = 0;
    BOOL ret;

    if (!win4wine_external_shell()) return FALSE;
    if (window->properties_process)
    {
        if (WaitForSingleObject( window->properties_process, 0 ) == WAIT_TIMEOUT)
        {
            if (window->properties) SetForegroundWindow( window->properties );
            return TRUE;
        }
        CloseHandle( window->properties_process );
        window->properties_process = NULL;
        window->properties = NULL;
    }

    if (win4wine_shell() == WIN4WINE_SHELL_WIN7) GetSystemDirectoryW( dir, ARRAY_SIZE(dir) );
    else if (!GetSystemWow64DirectoryW( dir, ARRAY_SIZE(dir) )) return FALSE;
    swprintf( path, ARRAY_SIZE(path), L"%s\\console.dll", dir );
    if (GetFileAttributesW( path ) == INVALID_FILE_ATTRIBUTES) return FALSE;
    swprintf( path, ARRAY_SIZE(path), L"%s\\rundll32.exe", dir );

    if (current && !(section = create_console_state( console ))) return FALSE;
    swprintf( cmdline, ARRAY_SIZE(cmdline), L"\"%s\" --console-properties %#x %#x", path,
              HandleToULong( console->win ), HandleToULong( section ));

    window->properties_defaults = !current;
    if (!current) prepare_defaults();
    mark_font_size( console, TRUE );
    if (current && window->link)
    {
        /* On Windows the sheet is in a process of the console, and looks at its startup information */
        si.StartupInfo.dwFlags |= STARTF_TITLEISLINKNAME;
        si.StartupInfo.lpTitle = window->link;
    }
    if (section)
    {
        InitializeProcThreadAttributeList( NULL, 1, 0, &size );
        if ((si.lpAttributeList = malloc( size )))
        {
            InitializeProcThreadAttributeList( si.lpAttributeList, 1, 0, &size );
            UpdateProcThreadAttribute( si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       &section, sizeof(section), NULL, NULL );
        }
    }
    ret = CreateProcessW( path, cmdline, NULL, NULL, !!section, EXTENDED_STARTUPINFO_PRESENT,
                          NULL, dir, &si.StartupInfo, &pi );
    free( si.lpAttributeList );
    if (section) CloseHandle( section );
    if (!ret) return FALSE;

    TRACE( "started %s\n", debugstr_w(cmdline) );
    AllowSetForegroundWindow( pi.dwProcessId );
    CloseHandle( pi.hThread );
    window->properties_process = pi.hProcess;
    return TRUE;
}

/* The property sheet's values, from the section HANDLE of its process */
static void update_properties( struct console *console, HANDLE handle )
{
    unsigned int i, count, old_attr = console->active->attr, max_width, max_height;
    struct console_config config;
    struct console_state *state;
    HANDLE section;

    if (!console->window->properties_process) return;
    if (!DuplicateHandle( console->window->properties_process, handle, GetCurrentProcess(), &section,
                          FILE_MAP_READ, FALSE, 0 )) return;
    state = MapViewOfFile( section, FILE_MAP_READ, 0, 0, sizeof(*state) );
    CloseHandle( section );
    if (!state) return;

    current_config( console, &config );
    config.win_width       = max( 1, state->window_size.X );
    config.win_height      = max( 1, state->window_size.Y );
    config.sb_width        = max( config.win_width, state->buffer_size.X );
    config.sb_height       = max( config.win_height, state->buffer_size.Y );
    config.cell_width      = max( 0, state->font_size.X );
    config.cell_height     = max( 1, state->font_size.Y );
    config.font_pitch_family = state->font_family;
    config.font_weight     = state->font_weight;
    lstrcpynW( config.face_name, state->face_name, ARRAY_SIZE(config.face_name) );
    config.cursor_size     = state->cursor_size;
    config.quick_edit      = state->quick_edit;
    config.fixed_pos       = !state->auto_position;
    config.insert_mode     = state->insert_mode;
    config.attr            = state->screen_attr;
    config.popup_attr      = state->popup_attr;
    config.history_mode    = state->history_no_dup;
    config.history_size    = max( 1, min( state->history_size, 999 ));
    config.history_buffers = state->history_buffers;
    config.screen_pos      = state->window_pos;
    memcpy( config.color_map, state->color_table, sizeof(config.color_map) );
    UnmapViewOfFile( state );
    map_raster_font( &config );
    TRACE( "%s\n", debugstr_config( &config ));

    /* no larger than the screen; the width of a TrueType font is about half its height */
    max_width  = GetSystemMetrics( SM_CXSCREEN ) / (config.cell_width ? config.cell_width : (config.cell_height + 1) / 2);
    max_height = GetSystemMetrics( SM_CYSCREEN ) / config.cell_height;
    config.win_width  = min( config.win_width, max( 1, max_width ));
    config.win_height = min( config.win_height, max( 1, max_height ));
    if (config.win_pos.X + config.win_width > config.sb_width)
        config.win_pos.X = config.sb_width - config.win_width;
    if (config.win_pos.Y + config.win_height > config.sb_height)
        config.win_pos.Y = config.sb_height - config.win_height;

    /* the text in the former colors gets the new ones */
    if (config.attr != old_attr)
    {
        count = console->active->width * console->active->height;
        for (i = 0; i < count; i++)
            if ((console->active->data[i].attr & 0xff) == (old_attr & 0xff))
                console->active->data[i].attr = (console->active->data[i].attr & ~0xff) | (config.attr & 0xff);
    }

    SetRect( &console->window->update, 0, 0, console->active->width - 1, console->active->height - 1 );
    apply_config( console, &config );
    if (config.fixed_pos)
        SetWindowPos( console->win, 0, config.screen_pos.x, config.screen_pos.y, 0, 0,
                      SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE );
}

static void end_properties( struct console *console )
{
    struct console_window *window = console->window;

    if (!window->properties_process) return;
    CloseHandle( window->properties_process );
    window->properties_process = NULL;
    window->properties = NULL;
    mark_font_size( console, FALSE );
}

static void resize_window( struct console *console, int width, int height )
{
    struct console_config config;

    current_config( console, &config );
    config.win_width  = width;
    config.win_height = height;

    /* auto size screen-buffer if it's now smaller than window */
    if (config.sb_width < config.win_width)
        config.sb_width = config.win_width;
    if (config.sb_height < config.win_height)
        config.sb_height = config.win_height;

    /* and reset window pos so that we don't display outside of the screen-buffer */
    if (config.win_pos.X + config.win_width > config.sb_width)
        config.win_pos.X = config.sb_width - config.win_width;
    if (config.win_pos.Y + config.win_height > config.sb_height)
        config.win_pos.Y = config.sb_height - config.win_height;

    apply_config( console, &config );
}

/* grays / ungrays the menu items according to their state */
static void set_menu_details( struct console *console, HMENU menu )
{
    EnableMenuItem( menu, IDS_COPY, MF_BYCOMMAND |
                    (console->window->in_selection ? MF_ENABLED : MF_GRAYED) );
    EnableMenuItem( menu, IDS_PASTE, MF_BYCOMMAND |
                    (win4wine_external_shell() /* as on Windows */ ||
                     IsClipboardFormatAvailable(CF_UNICODETEXT) ? MF_ENABLED : MF_GRAYED) );
    EnableMenuItem( menu, IDS_SCROLL, MF_BYCOMMAND | (win4wine_external_shell() ? MF_ENABLED : MF_GRAYED) );
    EnableMenuItem( menu, IDS_SEARCH, MF_BYCOMMAND | (win4wine_external_shell() ? MF_ENABLED : MF_GRAYED) );
}

static HMENU create_edit_menu(void)
{
    static const struct { WORD id, windows_id; } items[] =
    {
        { IDS_MARK, IDS_WIN_MARK }, { IDS_COPY, IDS_WIN_COPY }, { IDS_PASTE, IDS_WIN_PASTE },
        { IDS_SELECTALL, IDS_WIN_SELECTALL }, { IDS_SCROLL, IDS_WIN_SCROLL }, { IDS_SEARCH, IDS_WIN_SEARCH },
    };
    BOOL windows = windows_words();
    HMENU menu = CreatePopupMenu();
    WCHAR buff[256];
    unsigned int i;

    for (i = 0; menu && i < ARRAY_SIZE(items); i++)
    {
        LoadStringW( GetModuleHandleW( NULL ), windows ? items[i].windows_id : items[i].id,
                     buff, ARRAY_SIZE(buff) );
        InsertMenuW( menu, -1, MF_BYPOSITION|MF_STRING, items[i].id, buff );
    }
    return menu;
}

static BOOL fill_menu( HMENU menu, BOOL sep )
{
    HINSTANCE module = GetModuleHandleW( NULL );
    HMENU sub_menu;
    WCHAR buff[256];

    if (!menu) return FALSE;

    sub_menu = create_edit_menu();
    if (!sub_menu) return FALSE;

    if (sep && win4wine_external_shell())
    {
        /* Windows' console has its items right below Close, which has no key:
         * Alt+F4 does not close a console. */
        if (GetMenuStringW( menu, SC_CLOSE, buff, ARRAY_SIZE(buff), MF_BYCOMMAND ))
        {
            MENUITEMINFOW info = { .cbSize = sizeof(info), .fMask = MIIM_STRING, .dwTypeData = buff };
            buff[wcscspn( buff, L"\t" )] = 0;
            SetMenuItemInfoW( menu, SC_CLOSE, FALSE, &info );
        }
        sep = FALSE;
    }
    if (sep) InsertMenuW( menu, -1, MF_BYPOSITION|MF_SEPARATOR, 0, NULL );
    LoadStringW( module, IDS_EDIT, buff, ARRAY_SIZE(buff) );
    InsertMenuW( menu, -1, MF_BYPOSITION|MF_STRING|MF_POPUP, (UINT_PTR)sub_menu, buff );
    LoadStringW( module, !windows_words() ? IDS_DEFAULT :
                 win4wine_shell() == WIN4WINE_SHELL_WIN7 ? IDS_WIN7_DEFAULT : IDS_WIN_DEFAULT, buff, ARRAY_SIZE(buff) );
    InsertMenuW( menu, -1, MF_BYPOSITION|MF_STRING, IDS_DEFAULT, buff );
    LoadStringW( module, IDS_PROPERTIES, buff, ARRAY_SIZE(buff) );
    InsertMenuW( menu, -1, MF_BYPOSITION|MF_STRING, IDS_PROPERTIES, buff );

    return TRUE;
}

/* Windows' console is never larger than its screen buffer, nor than the whole
 * cells the work area has room for; maximized, it stays as wide as the buffer. */
static void limit_window_size( struct console *console, MINMAXINFO *info )
{
    struct screen_buffer *screen = console->active;
    DWORD style = GetWindowLongW( console->win, GWL_STYLE ) & ~(WS_HSCROLL | WS_VSCROLL);
    int cols, rows, border = GetSystemMetrics( SM_CXFRAME ), room_x, room_y;
    MONITORINFO monitor = { .cbSize = sizeof(monitor) };
    RECT frame = { 0 };

    if (!screen || !screen->font.width || !screen->font.height) return;
    if (!GetMonitorInfoW( MonitorFromWindow( console->win, MONITOR_DEFAULTTONEAREST ), &monitor )) return;
    AdjustWindowRectEx( &frame, style, FALSE, GetWindowLongW( console->win, GWL_EXSTYLE ) );
    /* a maximized window's frame is outside the work area */
    room_x = monitor.rcWork.right - monitor.rcWork.left + 2 * border - (frame.right - frame.left);
    room_y = monitor.rcWork.bottom - monitor.rcWork.top + 2 * border - (frame.bottom - frame.top);

    rows = min( room_y / screen->font.height, screen->height );
    if (rows < screen->height) room_x -= GetSystemMetrics( SM_CXVSCROLL );
    cols = min( room_x / screen->font.width, screen->width );
    if (cols < screen->width)
    {
        room_y -= GetSystemMetrics( SM_CYHSCROLL );
        rows = min( room_y / screen->font.height, screen->height );
    }
    if (cols <= 0 || rows <= 0) return;

    info->ptMaxSize.x = cols * screen->font.width + frame.right - frame.left;
    info->ptMaxSize.y = rows * screen->font.height + frame.bottom - frame.top;
    if (rows < screen->height) info->ptMaxSize.x += GetSystemMetrics( SM_CXVSCROLL );
    if (cols < screen->width) info->ptMaxSize.y += GetSystemMetrics( SM_CYHSCROLL );
    info->ptMaxTrackSize = info->ptMaxSize;
    /* the sunken edge stays visible (the text starts at the third pixel on XP) */
    info->ptMaxPosition.x = info->ptMaxPosition.y = -border;
}

/* XP draws a console's frame and scroll bars in the classic look also under a
 * visual style (its dialogs get the style's frame); Windows 7 draws the style's. */
static void set_classic_frame( HWND hwnd )
{
    void (WINAPI *set)(HWND);
    HMODULE theme;

    if (win4wine_shell() != WIN4WINE_SHELL_XP) return;
    if (!(theme = LoadLibraryW( L"uxtheme.dll" ))) return;
    if ((set = (void *)GetProcAddress( theme, "Win4WineSetClassicFrame" ))) set( hwnd );
}

static LRESULT window_create( HWND hwnd, const CREATESTRUCTW *create )
{
    struct console *console = create->lpCreateParams;
    HMENU sys_menu;

    TRACE( "%p\n", hwnd );

    SetWindowLongPtrW( hwnd, 0, (DWORD_PTR)console );
    console->win = hwnd;

    if (console->window)
    {
        sys_menu = GetSystemMenu( hwnd, FALSE );
        if (!sys_menu) return 0;
        /* Windows' right click gives the Edit menu itself */
        console->window->popup_menu = win4wine_external_shell() ? create_edit_menu() : CreatePopupMenu();
        if (!console->window->popup_menu) return 0;

        fill_menu( sys_menu, TRUE );
        if (!win4wine_external_shell()) fill_menu( console->window->popup_menu, FALSE );

        console->window->mem_dc = CreateCompatibleDC( 0 );
        set_classic_frame( hwnd );
    }
    return 0;
}

static LRESULT handle_message( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    struct console *console = (struct console *)GetWindowLongPtrW( hwnd, 0 );

    switch (msg)
    {
    case WM_CREATE:
        return window_create( hwnd, (const CREATESTRUCTW *)lparam );

    case WM_DESTROY:
        console->win = NULL;
        PostQuitMessage( 0 );
        break;

    case WM_TIMER:
    case WM_UPDATE_CONFIG:
        if (console->window && console->window->update_state == UPDATE_PENDING)
            update_window( console );
        break;

    case WM_PAINT:
        {
            PAINTSTRUCT ps;

            if (!console->window) break;

            BeginPaint( console->win, &ps );
            BitBlt( ps.hdc, 0, 0,
                    (console->active->win.right - console->active->win.left + 1) * console->active->font.width,
                    (console->active->win.bottom - console->active->win.top + 1) * console->active->font.height,
                    console->window->mem_dc,
                    console->active->win.left * console->active->font.width,
                    console->active->win.top  * console->active->font.height,
                    SRCCOPY );
            if (console->window->in_selection) update_selection( console, ps.hdc );
            EndPaint( console->win, &ps );
            break;
        }

    case WM_SHOWWINDOW:
        if (!console->window) break;
        if (wparam)
            update_window( console );
        else
        {
            if (console->window->bitmap) DeleteObject( console->window->bitmap );
            console->window->bitmap = NULL;
        }
        break;

    case WM_KEYDOWN:
    case WM_KEYUP:
        if (console->window && console->window->in_selection)
            handle_selection_key( console, msg == WM_KEYDOWN, wparam, lparam );
        else if (console->window && console->window->scrolling)
        {
            if (msg == WM_KEYDOWN) handle_scroll_key( console, wparam );
        }
        else
            record_key_input( console, msg == WM_KEYDOWN, wparam, lparam );
        break;

    case WM_GETMINMAXINFO:
        if (console && console->window && win4wine_external_shell())
            limit_window_size( console, (MINMAXINFO *)lparam );
        break;

    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
        /* Alt+Space opens the system menu (no WM_SYSCHAR comes: the message
         * loop does not translate the keys) */
        if (win4wine_external_shell() && wparam == VK_SPACE && console->window)
        {
            if (msg == WM_SYSKEYDOWN) SendMessageW( hwnd, WM_SYSCOMMAND, SC_KEYMENU, ' ' );
            break;
        }
        /* Alt+Enter is the full screen on Windows, and nothing where there is none */
        if (win4wine_external_shell() && wparam == VK_RETURN && console->window) break;
        record_key_input( console, msg == WM_SYSKEYDOWN, wparam, lparam );
        break;

    case WM_CHAR:
        if (console->window && console->window->in_selection)
            handle_selection_key( console, TRUE, LOBYTE( VkKeyScanW( (WCHAR)wparam ) ), lparam );
        else
            record_char_input( console, (WCHAR)wparam, lparam );
        break;

    case WM_LBUTTONDOWN:
        if (console->window && (console->window->quick_edit || console->window->in_selection))
        {
            if (console->window->in_selection)
                update_selection( console, 0 );

            if (console->window->quick_edit && console->window->in_selection)
            {
                console->window->in_selection = FALSE;
            }
            else
            {
                console->window->selection_end = get_cell( console, lparam );
                console->window->selection_start = console->window->selection_end;
                SetCapture( console->win );
                update_selection( console, 0 );
                console->window->in_selection = TRUE;
            }
        }
        else
        {
            record_mouse_input( console, get_cell(console, lparam), wparam, 0 );
        }
        break;

    case WM_MOUSEMOVE:
        if (console->window && (console->window->quick_edit || console->window->in_selection))
        {
            if (GetCapture() == console->win && console->window->in_selection &&
                (wparam & MK_LBUTTON))
            {
                move_selection( console, console->window->selection_start,
                                get_cell(console, lparam) );
            }
        }
        else
        {
            record_mouse_input( console, get_cell(console, lparam), wparam, MOUSE_MOVED );
        }
        break;

    case WM_LBUTTONUP:
        if (console->window && (console->window->quick_edit || console->window->in_selection))
        {
            if (GetCapture() == console->win && console->window->in_selection)
            {
                move_selection( console, console->window->selection_start,
                                get_cell(console, lparam) );
                ReleaseCapture();
            }
        }
        else
        {
            record_mouse_input( console, get_cell(console, lparam), wparam, 0 );
        }
        break;

    case WM_RBUTTONDOWN:
        /* Quick Edit mode: the right button copies the selection, or pastes */
        if (win4wine_external_shell() && console->window && console->window->quick_edit)
        {
            if (console->window->in_selection)
            {
                console->window->in_selection = FALSE;
                update_selection( console, 0 );
                copy_selection( console );
            }
            else paste_clipboard( console );
            break;
        }
        if (console->window && (wparam & (MK_CONTROL|MK_SHIFT)) == console->window->menu_mask)
        {
            POINT       pt;
            pt.x = (short)LOWORD(lparam);
            pt.y = (short)HIWORD(lparam);
            ClientToScreen( hwnd, &pt );
            set_menu_details( console, console->window->popup_menu );
            TrackPopupMenu( console->window->popup_menu, TPM_LEFTALIGN|TPM_TOPALIGN|TPM_RIGHTBUTTON,
                            pt.x, pt.y, 0, hwnd, NULL );
        }
        else
        {
            record_mouse_input( console, get_cell(console, lparam), wparam, 0 );
        }
        break;

    case WM_RBUTTONUP:
        /* no need to track for rbutton up when opening the popup... the event will be
         * swallowed by TrackPopupMenu */
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
        record_mouse_input( console, get_cell(console, lparam), wparam, 0 );
        break;

    case WM_LBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
        record_mouse_input( console, get_cell(console, lparam), wparam, DOUBLE_CLICK );
        break;

    case WM_SETFOCUS:
        if (console->window && console->active->cursor_visible)
        {
            CreateCaret( console->win, console->window->cursor_bitmap,
                         console->active->font.width, console->active->font.height );
            update_window_cursor( console );
        }
        break;

    case WM_KILLFOCUS:
        if (console->window && console->active->cursor_visible)
            DestroyCaret();
        break;

    case WM_SIZE:
        if (console->window && console->window->update_state != UPDATE_BUSY)
            resize_window( console,
                           max( LOWORD(lparam) / console->active->font.width, 20 ),
                           max( HIWORD(lparam) / console->active->font.height, 20 ));
        break;

    case WM_HSCROLL:
        {
            int win_width = console->active->win.right - console->active->win.left + 1;
            int x = console->active->win.left;

            if (!console->window) break;
            switch (LOWORD(wparam))
            {
            case SB_PAGEUP:     x -= 8;              break;
            case SB_PAGEDOWN:   x += 8;              break;
            case SB_LINEUP:     x--;                 break;
            case SB_LINEDOWN:   x++;                 break;
            case SB_THUMBTRACK: x = HIWORD(wparam);  break;
            default:                                 break;
            }
            x = min( max( x, 0 ), console->active->width - win_width );
            if (x != console->active->win.left)
            {
                console->active->win.left  = x;
                console->active->win.right = x + win_width - 1;
                update_window( console );
            }
            break;
        }

    case WM_MOUSEWHEEL:
        if (console->active->height <= console->active->win.bottom - console->active->win.top + 1)
        {
            record_mouse_input(console,  get_cell(console, lparam), wparam, MOUSE_WHEELED);
            break;
        }
        /* else fallthrough */
    case WM_VSCROLL:
        {
            int win_height = console->active->win.bottom - console->active->win.top + 1;
            int y = console->active->win.top;

            if (!console->window) break;

            if (msg == WM_MOUSEWHEEL)
            {
                UINT scroll_lines = 3;
                SystemParametersInfoW( SPI_GETWHEELSCROLLLINES, 0, &scroll_lines, 0 );
                scroll_lines *= -GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
                y += scroll_lines;
            }
            else
            {
                switch (LOWORD(wparam))
                {
                case SB_PAGEUP:     y -= 8;              break;
                case SB_PAGEDOWN:   y += 8;              break;
                case SB_LINEUP:     y--;                 break;
                case SB_LINEDOWN:   y++;                 break;
                case SB_THUMBTRACK: y = HIWORD(wparam);  break;
                default:                                 break;
                }
            }

            y = min( max( y, 0 ), console->active->height - win_height );
            if (y != console->active->win.top)
            {
                console->active->win.top    = y;
                console->active->win.bottom = y + win_height - 1;
                update_window( console );
            }
            break;
        }

    case WM_SYSCOMMAND:
        if (!console->window) break;
        /* Alt+F4 does not close a Windows console. The window manager takes
         * the key and asks to close the window; a menu's Close has the
         * pointer's place. */
        if (win4wine_external_shell() && wparam == SC_CLOSE && !lparam && GetKeyState( VK_MENU ) < 0)
            break;
        switch (wparam)
        {
        case IDS_DEFAULT:
            if (!open_properties( console, FALSE )) config_dialog( console, FALSE );
            break;
        case IDS_PROPERTIES:
            if (!open_properties( console, TRUE )) config_dialog( console, TRUE );
            break;
        default:
            return DefWindowProcW( hwnd, msg, wparam, lparam );
        }
        break;

    case WM_COMMAND:
        if (!console->window) break;
        switch (wparam)
        {
        case IDS_DEFAULT:
            if (!open_properties( console, FALSE )) config_dialog( console, FALSE );
            break;
        case IDS_PROPERTIES:
            if (!open_properties( console, TRUE )) config_dialog( console, TRUE );
            break;
        case IDS_MARK:
            console->window->selection_start.X = console->window->selection_start.Y = 0;
            console->window->selection_end.X = console->window->selection_end.Y = 0;
            update_selection( console, 0 );
            console->window->in_selection = TRUE;
            console->window->marking = TRUE;
            break;
        case IDS_COPY:
            if (console->window->in_selection)
            {
                console->window->in_selection = FALSE;
                update_selection( console, 0 );
                copy_selection( console );
            }
            break;
        case IDS_PASTE:
            paste_clipboard( console );
            break;
        case IDS_SELECTALL:
            console->window->selection_start.X = console->window->selection_start.Y = 0;
            console->window->selection_end.X = console->active->width - 1;
            console->window->selection_end.Y = win4wine_external_shell() ? last_text_row( console )
                                                                         : console->active->height - 1;
            update_selection( console, 0 );
            console->window->in_selection = TRUE;
            break;
        case IDS_SCROLL:
            console->window->scrolling = TRUE;
            break;
        case IDS_SEARCH:
            open_find_dialog( console );
            break;
        default:
            return DefWindowProcW( hwnd, msg, wparam, lparam );
        }
        break;

    case WM_INITMENUPOPUP:
        if (!console->window || !HIWORD(lparam)) return DefWindowProcW( hwnd, msg, wparam, lparam );
        set_menu_details( console, GetSystemMenu(console->win, FALSE) );
        break;

    case WM_CONSOLE_PROPERTIES_START:
        if (console->window) console->window->properties = (HWND)wparam;
        break;

    case WM_CONSOLE_PROPERTIES_UPDATE:
        if (console->window) update_properties( console, (HANDLE)wparam );
        break;

    case WM_CONSOLE_PROPERTIES_END:
        if (console->window) end_properties( console );
        break;

    default:
        return DefWindowProcW( hwnd, msg, wparam, lparam );
    }

    return 0;
}

static LRESULT WINAPI window_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    LRESULT ret = handle_message( hwnd, msg, wparam, lparam );
    struct console *console = (struct console *)GetWindowLongPtrW( hwnd, 0 );
    struct console_window *window = console ? console->window : NULL;

    if (window && console->win && win4wine_external_shell())
    {
        unsigned int states = (!window->in_selection ? 0 : window->marking ? 1 : 2) | (window->scrolling ? 4 : 0);
        if (!window->in_selection) window->marking = FALSE;
        if (states != window->title_states)
        {
            window->title_states = states;
            update_window_title( console );
        }
    }
    return ret;
}

void update_window_config( struct console *console, BOOL delay )
{
    const int delay_timeout = 50;

    if (!console->window || console->window->update_state != UPDATE_NONE) return;
    console->window->update_state = UPDATE_PENDING;
    if (delay)
        SetTimer( console->win, 1, delay_timeout, NULL );
    else
        PostMessageW( console->win, WM_UPDATE_CONFIG, 0, 0 );
}

void update_window_region( struct console *console, const RECT *update )
{
    RECT *window_rect = &console->window->update;
    window_rect->left   = min( window_rect->left,   update->left );
    window_rect->top    = min( window_rect->top,    update->top );
    window_rect->right  = max( window_rect->right,  update->right );
    window_rect->bottom = max( window_rect->bottom, update->bottom );
    update_window_config( console, TRUE );
}

/* The title of a console that was opened with a shortcut (STARTF_TITLEISLINKNAME)
 * is the shortcut's name in its folder, as on Windows. */
void get_startup_title( const STARTUPINFOW *si, WCHAR *title, unsigned int size )
{
    WCHAR ini[MAX_PATH], value[MAX_PATH], *ext;
    const WCHAR *name;

    lstrcpynW( title, si->lpTitle ? si->lpTitle : L"", size );
    if (!si->lpTitle || !(si->dwFlags & STARTF_TITLEISLINKNAME)) return;

    name = wcsrchr( si->lpTitle, '\\' );
    name = name ? name + 1 : si->lpTitle;
    if (name > si->lpTitle && name - si->lpTitle + ARRAY_SIZE(L"desktop.ini") <= ARRAY_SIZE(ini))
    {
        /* the localized one, as for the Start menu's items */
        lstrcpynW( ini, si->lpTitle, name - si->lpTitle + 1 );
        wcscat( ini, L"desktop.ini" );
        if (GetPrivateProfileStringW( L"LocalizedFileNames", name, NULL, value, ARRAY_SIZE(value), ini ) &&
            SUCCEEDED(SHLoadIndirectString( value, title, size, NULL )) && title[0])
            return;
    }
    lstrcpynW( title, name, size );
    if ((ext = wcsrchr( title, '.' )) && (!wcsicmp( ext, L".lnk" ) || !wcsicmp( ext, L".pif" ))) *ext = 0;
}

/* The icon that a shortcut names itself (the public shell link file format). */
static BOOL get_link_icon( const WCHAR *link, WCHAR *path, int *index )
{
    DWORD header[19], size, flag;
    WCHAR text[MAX_PATH];
    char textA[MAX_PATH];
    BOOL ret = FALSE;
    HANDLE file;
    WORD len;

    if (!(file = open_link( link, header ))) return FALSE;
    if (!(header[5] & LINK_HAS_ICON)) goto done;
    *index = header[14];
    /* the name, relative path, working directory and arguments come first */
    for (flag = LINK_HAS_NAME; flag <= LINK_HAS_ICON; flag <<= 1)
    {
        if (!(header[5] & flag)) continue;
        if (!read_file( file, &len, sizeof(len) )) goto done;
        size = header[5] & LINK_IS_UNICODE ? len * sizeof(WCHAR) : len;
        if (flag != LINK_HAS_ICON) SetFilePointer( file, size, NULL, FILE_CURRENT );
        else if (len && len < MAX_PATH)
        {
            if (header[5] & LINK_IS_UNICODE) ret = read_file( file, text, size );
            else if (read_file( file, textA, size ))
                ret = (len = MultiByteToWideChar( CP_ACP, 0, textA, len, text, MAX_PATH - 1 )) != 0;
        }
    }
    if (ret)
    {
        text[len] = 0;
        ret = ExpandEnvironmentStringsW( text, path, MAX_PATH ) - 1 < MAX_PATH;
    }

done:
    CloseHandle( file );
    return ret;
}

static BOOL set_window_icon( struct console *console, const WCHAR *path, int index )
{
    WCHAR directory[MAX_PATH], redirected[MAX_PATH];
    HICON large_icon = 0, small_icon = 0;
    UINT len;

    /* All shells but Windows 7's are 32-bit programs: what they and their
     * shortcuts call system32 is syswow64 for this one. */
    if (win4wine_external_shell() && win4wine_shell() != WIN4WINE_SHELL_WIN7 &&
        (len = GetSystemDirectoryW( directory, MAX_PATH )) && len < MAX_PATH &&
        !wcsnicmp( path, directory, len ) && path[len] == '\\' &&
        (len = GetSystemWow64DirectoryW( redirected, MAX_PATH )) &&
        len + wcslen( path + wcslen( directory )) < MAX_PATH)
    {
        wcscat( redirected, path + wcslen( directory ));
        if (GetFileAttributesW( redirected ) != INVALID_FILE_ATTRIBUTES) path = redirected;
    }

    PrivateExtractIconsW( path, index, GetSystemMetrics( SM_CXICON ), GetSystemMetrics( SM_CYICON ),
                          &large_icon, NULL, 1, 0 );
    PrivateExtractIconsW( path, index, GetSystemMetrics( SM_CXSMICON ), GetSystemMetrics( SM_CYSMICON ),
                          &small_icon, NULL, 1, 0 );
    if (!large_icon && !small_icon) return FALSE;
    SendMessageW( console->win, WM_SETICON, ICON_BIG, (LPARAM)large_icon );
    SendMessageW( console->win, WM_SETICON, ICON_SMALL, (LPARAM)small_icon );
    return TRUE;
}

/* The icon of the shortcut, or else of the program that the console is for:
 * the one that started this process. */
void set_startup_icon( struct console *console, const STARTUPINFOW *si )
{
    PROCESS_BASIC_INFORMATION info;
    DWORD size = MAX_PATH;
    WCHAR path[MAX_PATH];
    HANDLE process;
    int index;

    if ((si->dwFlags & STARTF_TITLEISLINKNAME) && si->lpTitle && get_link_icon( si->lpTitle, path, &index ) &&
        set_window_icon( console, path, index ))
        return;

    if (NtQueryInformationProcess( GetCurrentProcess(), ProcessBasicInformation, &info, sizeof(info), NULL )) return;
    if (!(process = OpenProcess( PROCESS_QUERY_LIMITED_INFORMATION, FALSE, info.InheritedFromUniqueProcessId ))) return;
    if (QueryFullProcessImageNameW( process, 0, path, &size )) set_window_icon( console, path, 0 );
    CloseHandle( process );
}

/* Windows 7 and ReactOS keep a title's settings under a name with %SystemRoot% for the
 * Windows directory: %SystemRoot%_system32_cmd.exe. NULL for other titles. */
static WCHAR *get_sheet_key( const WCHAR *config_key )
{
    static const WCHAR rootW[] = L"%SystemRoot%";
    WCHAR dir[MAX_PATH], *ret;
    size_t i, len = GetWindowsDirectoryW( dir, ARRAY_SIZE(dir) ), size;

    for (i = 0; i < len; i++) if (dir[i] == '\\') dir[i] = '_';
    if (!len || wcsnicmp( config_key, dir, len ) || (config_key[len] && config_key[len] != '_')) return NULL;
    size = ARRAY_SIZE(rootW) + wcslen( config_key + len );
    if ((ret = malloc( size * sizeof(WCHAR) ))) swprintf( ret, size, L"%s%s", rootW, config_key + len );
    return ret;
}

BOOL init_window( struct console *console )
{
    struct console_config config;
    WNDCLASSW wndclass;
    STARTUPINFOW si;
    CHARSETINFO ci;

    static struct console_window console_window;

    console->window = &console_window;
    if (!TranslateCharsetInfo( (DWORD *)(INT_PTR)GetACP(), &ci, TCI_SRCCODEPAGE ))
        return FALSE;

    console->window->ui_charset = ci.ciCharset;

    GetStartupInfoW(&si);
    if (si.lpTitle)
    {
        size_t i, title_len = wcslen( si.lpTitle );
        if (!(console->window->config_key = malloc( (title_len + 1) * sizeof(WCHAR) )))
            return FALSE;
        for (i = 0; i < title_len; i++)
            console->window->config_key[i] = si.lpTitle[i] == '\\' ? '_' : si.lpTitle[i];
        console->window->config_key[title_len] = 0;
        console->window->original_title = wcsdup( si.lpTitle );
        if (win4wine_external_shell() && (si.dwFlags & STARTF_TITLEISLINKNAME))
            console->window->link = wcsdup( si.lpTitle );
        if (win4wine_shell() == WIN4WINE_SHELL_WIN7 || win4wine_shell() == WIN4WINE_SHELL_REACTOS)
            console->window->sheet_key = get_sheet_key( console->window->config_key );
    }

    load_config( console->window->config_key, console->window->sheet_key, console->window->link, &config );
    if (si.dwFlags & STARTF_USECOUNTCHARS)
    {
        config.sb_width  = si.dwXCountChars;
        config.sb_height = si.dwYCountChars;
    }
    if (si.dwFlags & STARTF_USEFILLATTRIBUTE)
        config.attr = si.dwFillAttribute;

    wndclass.style         = CS_DBLCLKS;
    wndclass.lpfnWndProc   = window_proc;
    wndclass.cbClsExtra    = 0;
    wndclass.cbWndExtra    = sizeof(DWORD_PTR);
    wndclass.hInstance     = GetModuleHandleW(NULL);
    wndclass.hIcon         = LoadIconW( 0, (const WCHAR *)IDI_WINLOGO );
    wndclass.hCursor       = LoadCursorW( 0, (const WCHAR *)IDC_ARROW );
    wndclass.hbrBackground = GetStockObject( BLACK_BRUSH );
    wndclass.lpszMenuName  = NULL;
    wndclass.lpszClassName = L"WineConsoleClass";
    RegisterClassW(&wndclass);

    /* Windows' console has a sunken edge around its text */
    if (!CreateWindowExW( win4wine_external_shell() ? WS_EX_CLIENTEDGE : 0, wndclass.lpszClassName, NULL,
                        WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_THICKFRAME|WS_MINIMIZEBOX|
                        WS_MAXIMIZEBOX|WS_HSCROLL|WS_VSCROLL,
                        config.fixed_pos ? config.screen_pos.x : CW_USEDEFAULT,
                        config.fixed_pos ? config.screen_pos.y : CW_USEDEFAULT,
                        0, 0, 0, 0, wndclass.hInstance, console ))
        return FALSE;

    if (!config.face_name[0])
        set_first_font( console, &config );

    apply_config( console, &config );
    return TRUE;
}

void init_message_window( struct console *console )
{
    WNDCLASSW wndclass;

    wndclass.style         = CS_DBLCLKS;
    wndclass.lpfnWndProc   = window_proc;
    wndclass.cbClsExtra    = 0;
    wndclass.cbWndExtra    = sizeof(DWORD_PTR);
    wndclass.hInstance     = GetModuleHandleW( NULL );
    wndclass.hIcon         = 0;
    wndclass.hCursor       = 0;
    wndclass.hbrBackground = GetStockObject( BLACK_BRUSH );
    wndclass.lpszMenuName  = NULL;
    wndclass.lpszClassName = L"WineConsoleClass";
    RegisterClassW(&wndclass);

    CreateWindowW( wndclass.lpszClassName, NULL,
                   WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_THICKFRAME|WS_MINIMIZEBOX|
                   WS_MAXIMIZEBOX|WS_HSCROLL|WS_VSCROLL, CW_USEDEFAULT, CW_USEDEFAULT,
                   0, 0, HWND_MESSAGE, 0, wndclass.hInstance, console );
}

void teardown_window( struct console *console )
{
    if (console->window && !console->window->close_on_exit)
    {
        MSG msg;

        while (GetMessageW( &msg, 0, 0, 0 ))
        {
            if (msg.message == WM_QUIT) return;
            TranslateMessage( &msg );
            DispatchMessageW( &msg );
        }
    }
}
