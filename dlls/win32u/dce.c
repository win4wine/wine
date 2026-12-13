/*
 * Window painting functions
 *
 * Copyright 1993, 1994, 1995, 2001, 2004, 2005, 2008 Alexandre Julliard
 * Copyright 1996, 1997, 1999 Alex Korobka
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

#if 0
#pragma makedep unix
#endif

#include <assert.h>
#include <pthread.h>
#include "ntstatus.h"
#include "ntgdi_private.h"
#include "ntuser_private.h"
#include "wine/opengl_driver.h"
#include "wine/server.h"
#include "wine/debug.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(win);

static const struct ratio no_dpi;

struct dce
{
    struct list entry;         /* entry in global DCE list */
    HDC         hdc;
    HWND        hwnd;
    HRGN        clip_rgn;
    UINT        flags;
    LONG        count;         /* usage count; 0 or 1 for cache DCEs, always 1 for window DCEs,
                                  always >= 1 for class DCEs */
    /* win4wine: the server's last answer to get_visible_region, before clip_rgn is applied */
    HRGN        vis_rgn;       /* 0 if there is none */
    HWND        vis_hwnd;      /* window, flags and serials it was given for */
    DWORD       vis_flags;
    LONG        vis_serial;
    UINT        vis_child_serial;
    HWND        vis_top;       /* the rest of the answer */
    RECT        vis_win_rect;
    RECT        vis_top_rect;
    UINT        vis_change;    /* changed when the kept answer is dropped */
    BOOL        direct;        /* no window surface: the driver draws directly to the window */
};

static LONG direct_drawing;  /* a DC without a surface was released since the last flush */

/* changed when all kept visible regions are to be asked for again */
static LONG vis_rgn_serial;

/* win4wine: the visible region that came with the last update region, for the DC
 * that is taken next to erase or paint that window; protected by the user lock */
static struct
{
    HRGN rgn;                  /* 0 if there is none */
    HWND hwnd;
    HWND top;
    UINT flags;
    LONG serial;               /* vis_rgn_serial */
    UINT child_serial;
    RECT win_rect;
    RECT top_rect;
    UINT change;               /* changed when a DC is invalidated */
} paint_visible;

static struct list dce_list = LIST_INIT(dce_list);

static BOOL get_update_flags( HWND hwnd, HWND *child, UINT *flags );

/* win4wine: the surfaces of top-level windows just shown, kept off the screen
 * until the window and its children have painted, for at most HOLD_MS. */
#define HELD_SURFACES 8
#define HOLD_MS 300
#define HOLD_POSTED_MS 100
static struct
{
    struct window_surface *surface;  /* compared only, never used */
    HWND hwnd;
    DWORD until;
    UINT msg;     /* the driver waits for the paint, with this message */
    BOOL posted;  /* that message is on its way */
} held_surfaces[HELD_SURFACES];
static pthread_mutex_t held_surfaces_lock = PTHREAD_MUTEX_INITIALIZER;

#define DCE_CACHE_SIZE 64

static struct list window_surfaces = LIST_INIT( window_surfaces );
static pthread_mutex_t surfaces_lock = PTHREAD_MUTEX_INITIALIZER;

/*******************************************************************
 * Dummy window surface for windows that shouldn't get painted.
 */

static void dummy_surface_set_clip( struct window_surface *window_surface, const RECT *rects, UINT count )
{
    /* nothing to do */
}

static BOOL dummy_surface_flush( struct window_surface *window_surface, const RECT *rect, const RECT *dirty,
                                 const BITMAPINFO *color_info, const void *color_bits, BOOL shape_changed,
                                 const BITMAPINFO *shape_info, const void *shape_bits )
{
    /* nothing to do */
    return TRUE;
}

static void dummy_surface_destroy( struct window_surface *window_surface )
{
    /* nothing to do */
}

static const struct window_surface_funcs dummy_surface_funcs =
{
    .size = 0, /* never allocated */
    .set_clip = dummy_surface_set_clip,
    .flush = dummy_surface_flush,
    .destroy = dummy_surface_destroy
};

struct window_surface dummy_surface =
{
    .funcs = &dummy_surface_funcs,
    .ref = 1,
    .rect = {.right = 1, .bottom = 1},
    .mutex = PTHREAD_MUTEX_INITIALIZER,
};

/*******************************************************************
 * Off-screen window surface.
 */

static void offscreen_window_surface_set_clip( struct window_surface *surface, const RECT *rects, UINT count )
{
}

static BOOL offscreen_window_surface_flush( struct window_surface *surface, const RECT *rect, const RECT *dirty,
                                            const BITMAPINFO *color_info, const void *color_bits, BOOL shape_changed,
                                            const BITMAPINFO *shape_info, const void *shape_bits )
{
    return TRUE;
}

static void offscreen_window_surface_destroy( struct window_surface *surface )
{
}

static const struct window_surface_funcs offscreen_window_surface_funcs =
{
    .size = sizeof(struct window_surface),
    .set_clip = offscreen_window_surface_set_clip,
    .flush = offscreen_window_surface_flush,
    .destroy = offscreen_window_surface_destroy
};

static void create_offscreen_window_surface( HWND hwnd, const RECT *surface_rect, struct window_surface **window_surface )
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    struct window_surface *previous;
    BITMAPINFO *info = (BITMAPINFO *)buffer;

    TRACE( "hwnd %p, surface_rect %s, window_surface %p.\n", hwnd, wine_dbgstr_rect( surface_rect ), window_surface );

    /* check that old surface is an offscreen_window_surface, or release it */
    if ((previous = *window_surface) && previous->funcs == &offscreen_window_surface_funcs) return;

    memset( info, 0, sizeof(*info) );
    info->bmiHeader.biSize        = sizeof(info->bmiHeader);
    info->bmiHeader.biWidth       = surface_rect->right;
    info->bmiHeader.biHeight      = -surface_rect->bottom; /* top-down */
    info->bmiHeader.biPlanes      = 1;
    info->bmiHeader.biBitCount    = 32;
    info->bmiHeader.biSizeImage   = get_dib_image_size( info );
    info->bmiHeader.biCompression = BI_RGB;

    *window_surface = window_surface_create( &offscreen_window_surface_funcs, hwnd, surface_rect, info, 0 );

    if (previous) window_surface_release( previous );
}

struct scaled_surface
{
    struct window_surface  header;
    struct window_surface *target_surface;
    UINT                   dpi;
    struct ratio           scale;
};

static struct scaled_surface *get_scaled_surface( struct window_surface *window_surface )
{
    return CONTAINING_RECORD( window_surface, struct scaled_surface, header );
}

static void scaled_surface_set_clip( struct window_surface *window_surface, const RECT *rects, UINT count )
{
    struct scaled_surface *surface = get_scaled_surface( window_surface );
    HRGN hrgn = map_dpi_region( window_surface->clip_region, surface->dpi * surface->scale.den, surface->scale.num );
    window_surface_set_clip( surface->target_surface, hrgn );
    if (hrgn) NtGdiDeleteObjectApp( hrgn );
}

static BOOL scaled_surface_flush( struct window_surface *window_surface, const RECT *rect, const RECT *dirty,
                                  const BITMAPINFO *color_info, const void *color_bits, BOOL shape_changed,
                                  const BITMAPINFO *shape_info, const void *shape_bits )
{
    struct scaled_surface *surface = get_scaled_surface( window_surface );
    RECT src = *dirty, dst;
    HDC hdc_dst, hdc_src;

    src.left &= ~7;
    src.top &= ~7;
    src.right = (src.right + 7) & ~7;
    src.bottom = (src.bottom + 7) & ~7;

    dst = map_dpi_rect( src, surface->dpi * surface->scale.den, surface->scale.num );

    hdc_dst = NtGdiCreateCompatibleDC( 0 );
    hdc_src = NtGdiCreateCompatibleDC( 0 );

    NtGdiSelectBitmap( hdc_src, window_surface->color_bitmap );
    NtGdiSelectBitmap( hdc_dst, surface->target_surface->color_bitmap );

    /* FIXME: implement HALFTONE with alpha for layered surfaces */
    if (!window_surface->alpha_mask) set_stretch_blt_mode( hdc_dst, STRETCH_HALFTONE );

    NtGdiStretchBlt( hdc_dst, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top,
                     hdc_src, src.left, src.top, src.right - src.left, src.bottom - src.top,
                     SRCCOPY, 0 );

    NtGdiDeleteObjectApp( hdc_dst );
    NtGdiDeleteObjectApp( hdc_src );

    window_surface_lock( surface->target_surface );
    add_bounds_rect( &surface->target_surface->bounds, &dst );
    window_surface_unlock( surface->target_surface );

    if (shape_changed)
    {
        HRGN hrgn = map_dpi_region( window_surface->shape_region, surface->dpi * surface->scale.den, surface->scale.num );
        window_surface_set_shape( surface->target_surface, hrgn );
        if (hrgn) NtGdiDeleteObjectApp( hrgn );

        window_surface_set_layered( surface->target_surface, window_surface->color_key,
                                    window_surface->alpha_bits, window_surface->alpha_mask );
    }

    window_surface_flush( surface->target_surface );
    return TRUE;
}

static void scaled_surface_destroy( struct window_surface *window_surface )
{
    struct scaled_surface *surface = get_scaled_surface( window_surface );
    window_surface_release( surface->target_surface );
}

static const struct window_surface_funcs scaled_surface_funcs =
{
    .size = sizeof(struct scaled_surface),
    .set_clip = scaled_surface_set_clip,
    .flush = scaled_surface_flush,
    .destroy = scaled_surface_destroy
};

static void scaled_surface_set_target( struct scaled_surface *surface, struct window_surface *target, struct ratio scale )
{
    if (surface->target_surface) window_surface_release( surface->target_surface );
    window_surface_add_ref( (surface->target_surface = target) );
    surface->scale = scale;
}

static struct window_surface *scaled_surface_create( HWND hwnd, const RECT *surface_rect, UINT dpi, struct ratio scale,
                                                     struct window_surface *target_surface )
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    struct window_surface *window_surface;
    struct scaled_surface *surface;

    memset( info, 0, sizeof(*info) );
    info->bmiHeader.biSize        = sizeof(info->bmiHeader);
    info->bmiHeader.biWidth       = surface_rect->right;
    info->bmiHeader.biHeight      = -surface_rect->bottom; /* top-down */
    info->bmiHeader.biPlanes      = 1;
    info->bmiHeader.biBitCount    = 32;
    info->bmiHeader.biSizeImage   = get_dib_image_size( info );
    info->bmiHeader.biCompression = BI_RGB;

    if ((window_surface = window_surface_create( &scaled_surface_funcs, hwnd, surface_rect, info, 0 )))
    {
        surface = get_scaled_surface( window_surface );
        surface->dpi = dpi;
        scaled_surface_set_target( surface, target_surface, scale );
    }

    return window_surface;
}

static RECT get_surface_rect( RECT rect )
{
    OffsetRect( &rect, -rect.left, -rect.top );

    rect.left &= ~127;
    rect.top  &= ~127;
    rect.right  = max( rect.left + 128, (rect.right + 127) & ~127 );
    rect.bottom = max( rect.top + 128, (rect.bottom + 127) & ~127 );

    return rect;
}

void create_window_surface( HWND hwnd, BOOL create_layered, const RECT *surface_rect, struct ratio scale,
                            struct window_surface **window_surface )
{
    struct window_surface *previous, *driver_surface;
    UINT dpi = get_dpi_for_window( hwnd );
    RECT monitor_rect;

    monitor_rect = get_surface_rect( map_dpi_rect( *surface_rect, dpi * scale.den, scale.num ) );
    if ((driver_surface = get_driver_window_surface( *window_surface, scale )))
    {
        /* reuse the underlying driver surface only if it also matches the target monitor rect */
        if (EqualRect( &driver_surface->rect, &monitor_rect )) window_surface_add_ref( driver_surface );
        else window_surface_add_ref( (driver_surface = &dummy_surface) );
    }

    if (!user_driver->pCreateWindowSurface( hwnd, create_layered, &monitor_rect, &driver_surface ))
    {
        if (driver_surface) window_surface_release( driver_surface );
        if (*window_surface)
        {
            /* create an offscreen window surface if the driver doesn't implement CreateWindowSurface */
            create_offscreen_window_surface( hwnd, surface_rect, window_surface );
        }
        return;
    }

    if (!driver_surface || (dpi == scale.num && scale.den == 1))
    {
        if (*window_surface) window_surface_release( *window_surface );
        *window_surface = driver_surface;
        return;
    }

    /* reuse previous scaling surface, update its target to the driver surface */
    if ((previous = *window_surface) && previous->funcs == &scaled_surface_funcs)
    {
        struct scaled_surface *surface = get_scaled_surface( previous );
        scaled_surface_set_target( surface, driver_surface, scale );
        window_surface_release( driver_surface );
        return;
    }
    if (previous) window_surface_release( previous );

    *window_surface = scaled_surface_create( hwnd, surface_rect, dpi, scale, driver_surface );
    window_surface_release( driver_surface );
}

struct window_surface *get_driver_window_surface( struct window_surface *surface, struct ratio scale )
{
    if (!surface || surface == &dummy_surface) return surface;
    if (surface->funcs != &scaled_surface_funcs) return surface;
    if (memcmp( &get_scaled_surface( surface )->scale, &scale, sizeof(scale) )) return &dummy_surface;
    return get_scaled_surface( surface )->target_surface;
}

/* window surface common helpers */

static UINT get_color_component( UINT color, UINT mask )
{
    int shift;
    for (shift = 0; !(mask & 1); shift++) mask >>= 1;
    return (color * mask / 255) << shift;
}

static COLORREF get_color_key( const BITMAPINFO *info, COLORREF color_key )
{
    if (color_key == CLR_INVALID) return CLR_INVALID;
    if (info->bmiHeader.biBitCount <= 8) return CLR_INVALID;
    if (color_key & (1 << 24)) /* PALETTEINDEX */ return 0;
    if (color_key >> 16 == 0x10ff) /* DIBINDEX */ return 0;

    if (info->bmiHeader.biCompression == BI_BITFIELDS)
    {
        UINT *masks = (UINT *)info->bmiColors;
        return get_color_component( GetRValue( color_key ), masks[0] ) |
               get_color_component( GetGValue( color_key ), masks[1] ) |
               get_color_component( GetBValue( color_key ), masks[2] );
    }

    return (GetRValue( color_key ) << 16) | (GetGValue( color_key ) << 8) | GetBValue( color_key );
}

static void set_surface_shape_rect( BYTE *bits, UINT stride, const RECT *rect )
{
    BYTE *begin = bits + rect->top * stride, *end = bits + rect->bottom * stride;
    UINT l = rect->left / 8, l_mask, r = rect->right / 8, r_mask;

    /* 1bpp bitmaps use MSB for lowest X */
    l_mask = (1 << (8 - (rect->left & 7))) - 1;
    r_mask = (1 << (8 - (rect->right & 7))) - 1;
    if (r_mask == 0xff) { r--; r_mask = 0; } /* avoid writing to the next byte */

    if (rect->right - rect->left == 8 * stride) memset( begin, 0xff, end - begin );
    else if (l == r) for (bits = begin; bits < end; bits += stride) bits[l] |= l_mask & r_mask;
    else if (l < r)
    {
        for (bits = begin; bits < end; bits += stride)
        {
            bits[l] |= l_mask;
            memset( bits + l + 1, 0xff, r - l - 1 );
            bits[r] |= ~r_mask;
        }
    }
}

static void *window_surface_get_shape( struct window_surface *surface, BITMAPINFO *info )
{
    struct bitblt_coords coords = {0};
    struct gdi_image_bits gdi_bits;
    BITMAPOBJ *bmp;

    if (!(bmp = GDI_GetObjPtr( surface->shape_bitmap, NTGDI_OBJ_BITMAP ))) return NULL;
    get_image_from_bitmap( bmp, info, &gdi_bits, &coords );
    GDI_ReleaseObj( surface->shape_bitmap );

    return gdi_bits.ptr;
}

static BYTE shape_from_alpha_mask( UINT32 *bits, UINT32 alpha_mask, UINT32 alpha )
{
    BYTE i, bit, mask = 0;
    for (i = 0, bit = 7; i < 8; i++, bit--) mask |= ((bits[i] & alpha_mask) == alpha) << bit;
    return ~mask;
}

static BYTE shape_from_color_key_16( UINT16 *bits, UINT16 color_mask, UINT16 color_key )
{
    BYTE i, bit, mask = 0;
    for (i = 0, bit = 7; i < 8; i++, bit--) mask |= ((bits[i] & color_mask) == color_key) << bit;
    return ~mask;
}

static BYTE shape_from_color_key_32( UINT32 *bits, UINT32 color_mask, UINT32 color_key )
{
    BYTE i, bit, mask = 0;
    for (i = 0, bit = 7; i < 8; i++, bit--) mask |= ((bits[i] & color_mask) == color_key) << bit;
    return ~mask;
}

static BOOL set_surface_shape( struct window_surface *surface, const RECT *rect, const RECT *dirty,
                               const BITMAPINFO *color_info, void *color_bits )
{
    UINT width, height, x, y, shape_stride, color_stride, alpha_mask = surface->alpha_mask;
    char shape_buf[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *shape_info = (BITMAPINFO *)shape_buf;
    COLORREF color_key = surface->color_key;
    void *shape_bits, *old_shape = NULL;
    RECT *shape_rect, tmp_rect;
    WINEREGION *data;
    BOOL ret, is_new;

    width = color_info->bmiHeader.biWidth;
    height = abs( color_info->bmiHeader.biHeight );
    assert( !(width & 7) ); /* expect 1bpp bitmap to be aligned on bytes */

    if ((is_new = !surface->shape_bitmap)) surface->shape_bitmap = NtGdiCreateBitmap( width, height, 1, 1, NULL );
    if (!(shape_bits = window_surface_get_shape( surface, shape_info ))) return FALSE;

    if (!is_new)
    {
        old_shape = malloc( shape_info->bmiHeader.biSizeImage );
        memcpy( old_shape, shape_bits, shape_info->bmiHeader.biSizeImage );
    }

    color_stride = color_info->bmiHeader.biSizeImage / height;
    shape_stride = shape_info->bmiHeader.biSizeImage / abs( shape_info->bmiHeader.biHeight );

    if (!surface->shape_region) set_surface_shape_rect( shape_bits, shape_stride, dirty );
    else if ((data = GDI_GetObjPtr( surface->shape_region, NTGDI_OBJ_REGION )))
    {
        if (EqualRect( rect, dirty )) memset( shape_bits, 0, shape_info->bmiHeader.biSizeImage );
        for (shape_rect = data->rects; shape_rect < data->rects + data->numRects; shape_rect++)
        {
            if (!intersect_rect( &tmp_rect, shape_rect, dirty )) continue;
            set_surface_shape_rect( shape_bits, shape_stride, &tmp_rect );
        }
        GDI_ReleaseObj( surface->shape_region );
    }

    switch (color_info->bmiHeader.biBitCount)
    {
    case 16:
    {
        UINT *masks = (UINT *)color_info->bmiColors, color_mask;
        BYTE *shape = shape_bits, *color = color_bits;

        if (color_key == CLR_INVALID) color_mask = 0;
        else color_mask = masks[0] | masks[1] | masks[2];
        if (!color_mask) break;

        color += dirty->top * color_stride;
        shape += dirty->top * shape_stride;

        for (y = dirty->top; y < dirty->bottom; y++, color += color_stride, shape += shape_stride)
        {
            for (x = dirty->left; x < dirty->right; x += 8)
            {
                shape[x / 8] &= shape_from_color_key_16( (UINT16 *)color + x, color_mask, color_key );
            }
        }
        break;
    }
    case 24: case 32:
    {
        BYTE *shape = shape_bits, *color = color_bits;
        UINT color_mask, alpha = 0;

        if (color_key == CLR_INVALID) color_mask = 0;
        else if (color_info->bmiHeader.biCompression == BI_RGB) color_mask = 0xffffff;
        else
        {
            UINT *masks = (UINT *)color_info->bmiColors;
            color_mask = masks[0] | masks[1] | masks[2];
        }
        if (!alpha_mask && !color_mask) break;
        if (!alpha_mask) alpha = -1;

        color += dirty->top * color_stride;
        shape += dirty->top * shape_stride;

        for (y = dirty->top; y < dirty->bottom; y++, color += color_stride, shape += shape_stride)
        {
            for (x = dirty->left; x < dirty->right; x += 8)
            {
                shape[x / 8] &= shape_from_alpha_mask( (UINT32 *)color + x, alpha_mask, alpha );
                shape[x / 8] &= shape_from_color_key_32( (UINT32 *)color + x, color_mask, color_key );
            }
        }
        break;
    }
    }

    ret = is_new || memcmp( old_shape, shape_bits, shape_info->bmiHeader.biSizeImage );
    free( old_shape );
    return ret;
}

static BOOL clear_surface_shape( struct window_surface *surface )
{
    if (!surface->shape_bitmap) return FALSE;
    NtGdiDeleteObjectApp( surface->shape_bitmap );
    surface->shape_bitmap = 0;
    return TRUE;
}

static BOOL update_surface_shape( struct window_surface *surface, const RECT *rect, const RECT *dirty,
                                  const BITMAPINFO *color_info, void *color_bits )
{
    if (surface == &dummy_surface) return FALSE;

    if (surface->shape_region || surface->alpha_mask || surface->color_key != CLR_INVALID)
        return set_surface_shape( surface, rect, dirty, color_info, color_bits );
    else
        return clear_surface_shape( surface );
}

void *window_surface_get_color( struct window_surface *surface, BITMAPINFO *info )
{
    struct bitblt_coords coords = {0};
    struct gdi_image_bits gdi_bits;
    BITMAPOBJ *bmp;

    if (surface == &dummy_surface)
    {
        static BITMAPINFOHEADER header = {.biSize = sizeof(header), .biWidth = 1, .biHeight = 1,
                                          .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB};
        static DWORD dummy_data;

        info->bmiHeader = header;
        return &dummy_data;
    }

    if (!(bmp = GDI_GetObjPtr( surface->color_bitmap, NTGDI_OBJ_BITMAP ))) return NULL;
    get_image_from_bitmap( bmp, info, &gdi_bits, &coords );
    GDI_ReleaseObj( surface->color_bitmap );

    return gdi_bits.ptr;
}

struct window_surface *window_surface_create( const struct window_surface_funcs *funcs, HWND hwnd,
                                              const RECT *rect, BITMAPINFO *info, HBITMAP bitmap )
{
    struct window_surface *surface;

    if (!(surface = calloc( 1, funcs->size ))) return NULL;
    surface->funcs = funcs;
    surface->ref = 1;
    surface->hwnd = hwnd;
    surface->rect = *rect;
    surface->color_key = CLR_INVALID;
    surface->alpha_bits = -1;
    surface->alpha_mask = 0;
    reset_bounds( &surface->bounds );

    if (!bitmap) bitmap = NtGdiCreateDIBSection( 0, NULL, 0, info, DIB_RGB_COLORS, 0, 0, 0, NULL );
    if (!(surface->color_bitmap = bitmap))
    {
        free( surface );
        return NULL;
    }

    pthread_mutex_init( &surface->mutex, NULL );

    memset( window_surface_get_color( surface, info ), 0xff, info->bmiHeader.biSizeImage );

    TRACE( "created surface %p for hwnd %p rect %s\n", surface, hwnd, wine_dbgstr_rect( &surface->rect ) );
    return surface;
}

void window_surface_add_ref( struct window_surface *surface )
{
    InterlockedIncrement( &surface->ref );
}

void window_surface_release( struct window_surface *surface )
{
    ULONG ret = InterlockedDecrement( &surface->ref );
    if (!ret)
    {
        if (surface != &dummy_surface) pthread_mutex_destroy( &surface->mutex );
        if (surface->clip_region) NtGdiDeleteObjectApp( surface->clip_region );
        if (surface->color_bitmap) NtGdiDeleteObjectApp( surface->color_bitmap );
        if (surface->shape_bitmap) NtGdiDeleteObjectApp( surface->shape_bitmap );
        surface->funcs->destroy( surface );
        if (surface != &dummy_surface) free( surface );
    }
}

void window_surface_lock( struct window_surface *surface )
{
    if (surface == &dummy_surface) return;
    pthread_mutex_lock( &surface->mutex );
}

void window_surface_unlock( struct window_surface *surface )
{
    if (surface == &dummy_surface) return;
    pthread_mutex_unlock( &surface->mutex );
}

/*******************************************************************
 *           hold_window_surface
 *
 * win4wine: keep the surface of top-level window HWND, just shown, off the
 * screen until the window has painted. A new surface starts white, and the
 * first flush (an idle wait, or 50 ms of work) came while XP's Start menu was
 * still painting its children: it showed as a white box for about 100 ms on
 * an Atom N550. Windows shows such a window once it has painted.
 */
void hold_window_surface( struct window_surface *surface, HWND hwnd )
{
    DWORD now = NtGetTickCount();
    unsigned int i, slot = HELD_SURFACES;
    HWND lost = 0;
    UINT msg = 0;

    pthread_mutex_lock( &held_surfaces_lock );
    for (i = 0; i < HELD_SURFACES; i++)
    {
        if (held_surfaces[i].surface && held_surfaces[i].hwnd == hwnd) { slot = i; break; }
        if (slot == HELD_SURFACES && (!held_surfaces[i].surface || (int)(now - held_surfaces[i].until) >= 0))
            slot = i;
    }
    if (slot < HELD_SURFACES)
    {
        /* the same window keeps its message, for the end of the new hold */
        if (!held_surfaces[slot].surface) held_surfaces[slot].msg = 0;
        else if (held_surfaces[slot].hwnd != hwnd)
        {
            lost = held_surfaces[slot].hwnd;
            msg = held_surfaces[slot].msg;
            held_surfaces[slot].msg = 0;
        }
        held_surfaces[slot].surface = surface;
        held_surfaces[slot].hwnd = hwnd;
        held_surfaces[slot].posted = FALSE;
        held_surfaces[slot].until = now + HOLD_MS;
    }
    pthread_mutex_unlock( &held_surfaces_lock );
    if (msg) NtUserPostMessage( lost, msg, 0, 0 );
}

/* win4wine: the window whose border the user drags, while it gets its new size */
HWND sizing_window;
/* a second surface with the picture shown until it has painted, and whether that is
 * newer than what is in the window's own surface */
static struct window_surface *sizing_surface;
static BOOL sizing_unpainted;
BOOL sizing_picture_first;   /* the picture comes before the size: the window gets smaller */
static HWND sizing_painter;  /* the window while it paints in the drag */
BOOL following_pointer;      /* asking where the pointer is, to show the border there */

/* Whether HWND or a window in it still has to paint. */
static BOOL has_paint_pending( HWND hwnd )
{
    UINT flags = UPDATE_NONCLIENT | UPDATE_PAINT | UPDATE_ALLCHILDREN;
    return get_update_flags( hwnd, NULL, &flags ) && (flags & (UPDATE_NONCLIENT | UPDATE_PAINT));
}

/*******************************************************************
 *           window_surface_notify_painted
 *
 * win4wine: when the surface of HWND is held, post MSG to it once it has
 * painted, and return TRUE. The surface stays held until the call with MSG 0,
 * for at most HOLD_POSTED_MS. A window with nothing left to paint may still
 * be drawing its last part; the next flush ends its hold.
 */
W32KAPI BOOL window_surface_notify_painted( HWND hwnd, UINT msg )
{
    DWORD now = NtGetTickCount();
    unsigned int i;
    BOOL ret = FALSE;

    pthread_mutex_lock( &held_surfaces_lock );
    for (i = 0; i < HELD_SURFACES && !ret; i++)
    {
        if (!held_surfaces[i].surface || held_surfaces[i].hwnd != hwnd) continue;
        if ((int)(now - held_surfaces[i].until) >= 0) continue;
        if (!(held_surfaces[i].msg = msg)) held_surfaces[i].surface = NULL;
        ret = TRUE;
    }
    pthread_mutex_unlock( &held_surfaces_lock );
    return ret;
}

/* win4wine: surfaces whose window frame is being painted, in two passes (the
 * classic frame here, then the themed one over it in user32). */
#define FRAME_HOLD_MS 300
static struct
{
    struct window_surface *surface;  /* compared only, never used */
    unsigned int count;
    DWORD until;
} held_frames[HELD_SURFACES];

/*******************************************************************
 *           hold_window_frame
 *
 * win4wine: keep the surface that HWND draws into off the screen while its
 * frame is painted (HOLD), until the matching call without HOLD, for at most
 * FRAME_HOLD_MS. Any thread that waits flushes every surface of the process,
 * and a flush between the two passes showed XP's Explorer's windows with
 * classic frames for a moment. Calls nest.
 */
void hold_window_frame( HWND hwnd, BOOL hold )
{
    struct window_surface *surface;
    DWORD now = NtGetTickCount();
    unsigned int i, slot = HELD_SURFACES;
    WND *win;

    if (!(win = get_win_ptr( NtUserGetAncestor( hwnd, GA_ROOT ) ))) return;
    if (win == WND_OTHER_PROCESS || win == WND_DESKTOP) return;
    surface = win->surface;
    release_win_ptr( win );
    if (!surface) return;

    pthread_mutex_lock( &held_surfaces_lock );
    for (i = 0; i < HELD_SURFACES; i++)
    {
        BOOL expired = !held_frames[i].count || (int)(now - held_frames[i].until) >= 0;
        if (held_frames[i].surface == surface && !expired) { slot = i; break; }
        if (slot == HELD_SURFACES && expired) slot = i;
    }
    if (slot < HELD_SURFACES)
    {
        if (held_frames[slot].surface != surface || (int)(now - held_frames[slot].until) >= 0)
            held_frames[slot].count = 0;
        held_frames[slot].surface = surface;
        if (hold)
        {
            if (!held_frames[slot].count++) held_frames[slot].until = now + FRAME_HOLD_MS;
        }
        else if (held_frames[slot].count) held_frames[slot].count--;
    }
    pthread_mutex_unlock( &held_surfaces_lock );
}

/*******************************************************************
 *           flush_window_surface
 *
 * win4wine: show what has been drawn into HWND, for a program that draws
 * again and again without waiting for messages.
 */
void flush_window_surface( HWND hwnd )
{
    struct window_surface *surface;
    WND *win;

    if (!(win = get_win_ptr( hwnd ))) return;
    if (win == WND_OTHER_PROCESS || win == WND_DESKTOP) return;
    if ((surface = win->surface)) window_surface_add_ref( surface );
    release_win_ptr( win );
    if (!surface) return;
    window_surface_flush( surface );
    window_surface_release( surface );
}

/* the parts of a window's picture that keep their size: the caption's height, the frame's
 * right and bottom edges with what lies along them, and the end of the caption with its
 * buttons */
struct sized_margins
{
    int title, caption, right, bottom, buttons;
};

static void get_sized_margins( const struct window_rects *rects, struct sized_margins *margins )
{
    margins->caption = rects->client.top - rects->visible.top;
    /* without the menu bar */
    margins->title = min( margins->caption, get_system_metrics( SM_CYCAPTION ) + get_system_metrics( SM_CYFRAME ) +
                          get_system_metrics( SM_CXPADDEDBORDER ));
    /* with the sunken edge that a window in the client area often has */
    margins->right = rects->visible.right - rects->client.right + get_system_metrics( SM_CXEDGE );
    margins->bottom = rects->visible.bottom - rects->client.bottom + get_system_metrics( SM_CYEDGE );
    margins->buttons = margins->right + 6 * (get_system_metrics( SM_CXSIZE ) + 2);
    /* and scroll bars with the arrows at their ends, and a status bar, which stay at the edges too */
    margins->right += 2 * get_system_metrics( SM_CXVSCROLL );
    margins->bottom += 2 * get_system_metrics( SM_CYHSCROLL ) + 4;
}

static BOOL can_stretch( const SIZE *old_size, const SIZE *new_size, const struct sized_margins *margins )
{
    if (margins->right < 0 || margins->bottom < 0 || margins->caption < 0) return FALSE;
    return min( old_size->cx, new_size->cx ) > 2 * margins->right + 2 &&
           min( old_size->cy, new_size->cy ) > margins->caption + margins->bottom + 1;
}

/* where a pixel of a window that is now NEW_SIZE large comes from in its picture of
 * OLD_SIZE: the last MARGIN pixels stay at the end, the ones before them are repeated */
static inline int stretched_pos( int pos, int old_size, int new_size, int margin )
{
    if (pos >= new_size - margin) return pos - new_size + old_size;
    return min( pos, old_size - margin - 1 );
}

/* the window's shape RGN (XP's round corners) in its new size, before the theme sets it,
 * and what is clipped (OLD_CLIP) */
static void stretch_surface_shape( struct window_surface *surface, HRGN rgn, HRGN old_clip,
                                   const SIZE *old_size, const SIZE *new_size )
{
    HRGN shape = 0, clip = 0, new_part, old_part;
    RGNDATA *data;
    RECT *rects;
    DWORD i, size;

    if (rgn && (size = NtGdiGetRegionData( rgn, 0, NULL )) && (data = malloc( size )))
    {
        if (NtGdiGetRegionData( rgn, size, data ))
        {
            rects = (RECT *)data->Buffer;
            for (i = 0; i < data->rdh.nCount; i++)
            {
                if (rects[i].left > old_size->cx / 2) rects[i].left += new_size->cx - old_size->cx;
                if (rects[i].right > old_size->cx / 2) rects[i].right += new_size->cx - old_size->cx;
                if (rects[i].top > old_size->cy / 2) rects[i].top += new_size->cy - old_size->cy;
                if (rects[i].bottom > old_size->cy / 2) rects[i].bottom += new_size->cy - old_size->cy;
            }
            SetRect( &data->rdh.rcBound, 0, 0, new_size->cx, new_size->cy );
            shape = NtGdiExtCreateRegion( NULL, size, data );
        }
        free( data );
    }

    /* the part that is not in the old shape or size was clipped; what else is clipped stays so */
    if (old_clip)
    {
        clip = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        NtGdiCombineRgn( clip, old_clip, 0, RGN_COPY );
        new_part = NtGdiCreateRectRgn( 0, 0, new_size->cx, new_size->cy );
        old_part = NtGdiCreateRectRgn( 0, 0, old_size->cx, old_size->cy );
        if (shape)
        {
            NtGdiCombineRgn( new_part, new_part, shape, RGN_AND );
            NtGdiCombineRgn( old_part, old_part, rgn, RGN_AND );
        }
        NtGdiCombineRgn( new_part, new_part, old_part, RGN_DIFF );
        NtGdiCombineRgn( clip, clip, new_part, RGN_OR );
        NtGdiDeleteObjectApp( new_part );
        NtGdiDeleteObjectApp( old_part );
    }

    window_surface_lock( surface );
    if (surface->shape_region) NtGdiDeleteObjectApp( surface->shape_region );
    surface->shape_region = shape;
    window_surface_unlock( surface );
    window_surface_set_clip( surface, clip );
    if (clip) NtGdiDeleteObjectApp( clip );
}

/* the driver's window has the other surface's shape: send this one's with the next flush */
static void forget_surface_shape( struct window_surface *surface )
{
    window_surface_lock( surface );
    if (surface->shape_region && surface->shape_bitmap)
    {
        NtGdiDeleteObjectApp( surface->shape_bitmap );
        surface->shape_bitmap = 0;
    }
    window_surface_unlock( surface );
}

/* Move the places where the picture is cut to grow or shrink further in, to the row and
 * the column with the fewest changes, as between two buttons or two lines of text, and
 * that are like the ones before them: not a control's border. */
static void find_gaps( const DWORD *bits, const SIZE *size, struct sized_margins *margins )
{
    int x, y, count, best, right = margins->right, bottom = margins->bottom;

    for (y = bottom, best = INT_MAX; y < min( bottom + 60, size->cy / 4 ); y++)
    {
        const DWORD *row = bits + (size->cy - y - 1) * size->cx;
        for (x = 1, count = 0; x < size->cx; x++) count += (row[x] != row[x - 1]) + (row[x] != row[x - size->cx]);
        if (count >= best) continue;
        best = count;
        margins->bottom = y;
    }
    for (x = right, best = INT_MAX; x < min( right + 120, size->cx / 4 ); x++)
    {
        const DWORD *col = bits + size->cx - x - 1;
        for (y = margins->title + 1, count = 0; y < size->cy; y++)
            count += (col[y * size->cx] != col[(y - 1) * size->cx]) + (col[y * size->cx] != col[y * size->cx - 1]);
        if (count >= best) continue;
        best = count;
        margins->right = x;
    }
}

/* Draw the picture OLD_BITS of OLD_SIZE in NEW_SIZE. Both may be the same. */
static BOOL stretch_picture( DWORD *new_bits, int new_stride, const SIZE *new_size, const DWORD *old_bits, int old_stride,
                             const SIZE *old_size, const struct sized_margins *margins )
{
    int i, x, y, src_y, margin, count, buttons = min( margins->buttons, min( old_size->cx, new_size->cx ) / 2 );
    DWORD *row, *dst;

    if (!(row = malloc( old_size->cx * sizeof(*row) ))) return FALSE;
    /* in an order that reads each row before it is written, when both are the same */
    for (i = 0; i < new_size->cy; i++)
    {
        y = new_size->cy > old_size->cy ? new_size->cy - 1 - i : i;
        src_y = stretched_pos( y, old_size->cy, new_size->cy, margins->bottom );
        margin = y < margins->title ? buttons : margins->right;
        count = min( old_size->cx, new_size->cx ) - margin;
        dst = new_bits + y * new_stride;
        memcpy( row, old_bits + src_y * old_stride, old_size->cx * sizeof(*row) );
        memcpy( dst, row, count * sizeof(*row) );
        for (x = count; x < new_size->cx - margin; x++) dst[x] = row[count - 1];
        memcpy( dst + new_size->cx - margin, row + old_size->cx - margin, margin * sizeof(*row) );
    }
    free( row );
    return TRUE;
}

/*******************************************************************
 *           stretch_sized_surface
 *
 * win4wine: make the picture of a window whose border the user drags, in its new
 * size, before the window paints: the old one with the frame and the caption's
 * buttons at the new edges, and the pixels next to them repeated in between.
 * The new part of a surface is white otherwise. It goes to a surface of its own:
 * child windows that move take their pixels along in the window's.
 */
BOOL stretch_sized_surface( HWND hwnd, struct window_surface *old_surface, struct window_surface *window_surface,
                            const struct window_rects *old_rects, const struct window_rects *new_rects )
{
    struct window_surface *new_surface = sizing_surface;
    char old_buf[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )], new_buf[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *old_info = (BITMAPINFO *)old_buf, *new_info = (BITMAPINFO *)new_buf;
    SIZE old_size = { old_rects->visible.right - old_rects->visible.left, old_rects->visible.bottom - old_rects->visible.top };
    SIZE new_size = { new_rects->visible.right - new_rects->visible.left, new_rects->visible.bottom - new_rects->visible.top };
    struct sized_margins margins;
    HRGN region = 0, clip = 0;
    int old_stride, new_stride;
    DWORD *old_bits, *new_bits;
    RECT dummy;
    BOOL ret = FALSE;

    if (old_surface == &dummy_surface || window_surface == &dummy_surface) return FALSE;
    if (window_surface->funcs == &scaled_surface_funcs || window_surface->funcs == &offscreen_window_surface_funcs) return FALSE;
    /* the last picture, unless the window has painted since */
    if (sizing_surface && sizing_unpainted) old_surface = sizing_surface;
    if (!new_surface || !EqualRect( &new_surface->rect, &window_surface->rect ))
    {
        new_surface = NULL;
        if (!user_driver->pCreateWindowSurface( hwnd, FALSE, &window_surface->rect, &new_surface ) || !new_surface) goto done;
    }
    if (old_surface->rect.left || old_surface->rect.top || new_surface->rect.left || new_surface->rect.top) goto done;
    if (old_surface->rect.right < old_size.cx || old_surface->rect.bottom < old_size.cy) goto done;
    if (new_surface->rect.right < new_size.cx || new_surface->rect.bottom < new_size.cy) goto done;
    get_sized_margins( new_rects, &margins );
    if (!can_stretch( &old_size, &new_size, &margins )) goto done;

    window_surface_lock( old_surface );
    if (new_surface != old_surface) window_surface_lock( new_surface );

    old_bits = window_surface_get_color( old_surface, old_info );
    new_bits = window_surface_get_color( new_surface, new_info );
    if (old_bits && new_bits && old_info->bmiHeader.biBitCount == 32 && new_info->bmiHeader.biBitCount == 32)
    {
        old_stride = old_info->bmiHeader.biWidth;
        new_stride = new_info->bmiHeader.biWidth;
        if (old_info->bmiHeader.biHeight > 0)
        {
            old_bits += (old_info->bmiHeader.biHeight - 1) * old_stride;
            old_stride = -old_stride;
        }
        if (new_info->bmiHeader.biHeight > 0)
        {
            new_bits += (new_info->bmiHeader.biHeight - 1) * new_stride;
            new_stride = -new_stride;
        }
        ret = stretch_picture( new_bits, new_stride, &new_size, old_bits, old_stride, &old_size, &margins );
        SetRect( &new_surface->bounds, 0, 0, new_size.cx, new_size.cy );
    }

    if (new_surface != old_surface) window_surface_unlock( new_surface );
    window_surface_unlock( old_surface );

done:
    if (!ret)
    {
        /* the last picture has the old size: the next step starts from the window's own */
        if (new_surface && new_surface != sizing_surface) window_surface_release( new_surface );
        if (sizing_surface) window_surface_release( sizing_surface );
        sizing_surface = NULL;
        return FALSE;
    }
    if (new_surface != sizing_surface)
    {
        if (sizing_surface) window_surface_release( sizing_surface );
        sizing_surface = new_surface;
    }
    if (get_window_region( hwnd, FALSE, &region, &dummy )) region = 0;
    window_surface_lock( window_surface );
    if (window_surface->clip_region)
    {
        clip = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        NtGdiCombineRgn( clip, window_surface->clip_region, 0, RGN_COPY );
    }
    window_surface_unlock( window_surface );
    stretch_surface_shape( new_surface, region, clip, &old_size, &new_size );
    if (region) NtGdiDeleteObjectApp( region );
    if (clip) NtGdiDeleteObjectApp( clip );
    return TRUE;
}

/* win4wine: show that picture; all of SURFACE, the window's own, follows when it has painted */
void show_stretched_surface( struct window_surface *surface )
{
    forget_surface_shape( sizing_surface );
    window_surface_flush( sizing_surface );
    forget_surface_shape( surface );
    window_surface_lock( surface );
    surface->bounds = surface->rect;
    window_surface_unlock( surface );
}

/* win4wine: before a step of the drag, and with HWND 0 after the last one */
void start_sizing_window( HWND hwnd )
{
    if (hwnd) sizing_unpainted = has_paint_pending( hwnd );
    else if (sizing_surface)
    {
        window_surface_release( sizing_surface );
        sizing_surface = NULL;
    }
    sizing_window = hwnd;
}

/*******************************************************************
 *           paint_sized_window
 *
 * win4wine: after a step of the drag. The next mouse move comes before WM_PAINT;
 * paint when the last time (LAST) is long ago, or the contents would only
 * follow when the pointer stops.
 */
#define SIZED_PAINT_MS 100
void paint_sized_window( HWND hwnd, DWORD *last )
{
    if (NtGetTickCount() - *last < SIZED_PAINT_MS) return;
    /* the last child to paint has nothing pending while it still draws */
    sizing_painter = hwnd;
    NtUserRedrawWindow( hwnd, NULL, 0, RDW_UPDATENOW | RDW_ALLCHILDREN );
    sizing_painter = 0;
    flush_window_surface( hwnd );
    *last = NtGetTickCount();
}

/* win4wine: while the user drags a border with the mouse, the screen shows the window as
 * large as the pointer has it, and the program gets a new size when it is done with the last
 * one. PICTURE is what the window last painted; the screen has that, stretched to RECTS. */
static struct
{
    HWND hwnd;
    BOOL shown;                  /* the screen has the stretched picture, not the window's surface */
    BOOL old;                    /* the window has shown itself since the picture */
    struct window_rects rects;
    DWORD *bits;                 /* the picture, top down */
    SIZE size;
    struct sized_margins margins;
    HRGN region, clip;           /* the window's region and what its surface clips, then */
} followed;

/* the window's surface, when a picture can be made of it, and its rectangles */
static struct window_surface *get_followed_surface( HWND hwnd, struct window_rects *rects )
{
    struct window_surface *surface;
    WND *win;

    if (!(win = get_win_ptr( hwnd )) || win == WND_OTHER_PROCESS || win == WND_DESKTOP) return NULL;
    if ((surface = win->surface)) window_surface_add_ref( surface );
    *rects = win->rects;
    release_win_ptr( win );
    if (!surface) return NULL;
    if (surface != &dummy_surface && surface->funcs != &scaled_surface_funcs &&
        surface->funcs != &offscreen_window_surface_funcs && !surface->alpha_mask &&
        surface->color_key == CLR_INVALID && surface->alpha_bits == -1 && !surface->rect.left && !surface->rect.top &&
        surface->rect.right >= rects->visible.right - rects->visible.left &&
        surface->rect.bottom >= rects->visible.bottom - rects->visible.top)
        return surface;
    window_surface_release( surface );
    return NULL;
}

/* Take a new picture when the window has painted since the last one. */
static BOOL take_followed_picture(void)
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    struct window_surface *surface;
    struct window_rects rects;
    HRGN region = 0;
    BOOL ret = FALSE;
    RECT dummy;
    DWORD *src, *bits;
    int y, stride;
    SIZE size;

    if (!followed.old && has_paint_pending( followed.hwnd )) return FALSE;
    if (!(surface = get_followed_surface( followed.hwnd, &rects ))) return FALSE;
    size.cx = rects.visible.right - rects.visible.left;
    size.cy = rects.visible.bottom - rects.visible.top;
    if (get_window_region( followed.hwnd, FALSE, &region, &dummy )) region = 0;

    window_surface_lock( surface );
    if (followed.bits && !followed.old && size.cx == followed.size.cx && size.cy == followed.size.cy && IsRectEmpty( &surface->bounds )) goto done;
    if (size.cx <= 0 || size.cy <= 0 || !(src = window_surface_get_color( surface, info )) || info->bmiHeader.biBitCount != 32) goto done;
    if (!followed.bits || size.cx != followed.size.cx || size.cy != followed.size.cy)
    {
        if (!(bits = realloc( followed.bits, size.cx * size.cy * sizeof(*bits) ))) goto done;
        followed.bits = bits;
        followed.size = size;
    }
    stride = info->bmiHeader.biWidth;
    if (info->bmiHeader.biHeight > 0)
    {
        src += (info->bmiHeader.biHeight - 1) * stride;
        stride = -stride;
    }
    for (y = 0; y < size.cy; y++) memcpy( followed.bits + y * size.cx, src + y * stride, size.cx * sizeof(*src) );
    get_sized_margins( &rects, &followed.margins );
    find_gaps( followed.bits, &size, &followed.margins );
    followed.old = FALSE;
    reset_bounds( &surface->bounds );
    if (followed.region) NtGdiDeleteObjectApp( followed.region );
    followed.region = region;
    region = 0;
    if (followed.clip) NtGdiDeleteObjectApp( followed.clip );
    followed.clip = 0;
    if (surface->clip_region)
    {
        followed.clip = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        NtGdiCombineRgn( followed.clip, surface->clip_region, 0, RGN_COPY );
    }
    ret = TRUE;
done:
    window_surface_unlock( surface );
    window_surface_release( surface );
    if (region) NtGdiDeleteObjectApp( region );
    return ret;
}

/* Give the driver's window the size that the screen shows. */
static void set_followed_size( HWND hwnd, const struct window_rects *rects )
{
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | WINE_SWP_RESIZABLE;
    struct window_rects monitor_rects = map_window_rects_virt_to_raw( *rects, get_thread_dpi() );
    user_driver->pWindowPosChanged( hwnd, 0, 0, flags, &monitor_rects, NULL );
}

/* the window's rectangles if WINDOW were its window rectangle */
static void get_followed_rects( const RECT *window, struct window_rects *rects )
{
    struct window_rects old = *rects;

    rects->window = *window;
#define MOVE_EDGES(r) SetRect( &rects->r, window->left + old.r.left - old.window.left, window->top + old.r.top - old.window.top, \
                               window->right + old.r.right - old.window.right, window->bottom + old.r.bottom - old.window.bottom )
    MOVE_EDGES( visible );
    MOVE_EDGES( client );
#undef MOVE_EDGES
}

/* except in KEEP, if there is one */
static BOOL draw_followed_picture( struct window_surface *surface, const SIZE *size, const RECT *keep )
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    DWORD *bits, *picture = NULL;
    int stride, y, left, right;
    BOOL ret = FALSE;

    if (keep && !(picture = malloc( size->cx * size->cy * sizeof(*picture) ))) return FALSE;
    window_surface_lock( surface );
    if ((bits = window_surface_get_color( surface, info )) && info->bmiHeader.biBitCount == 32)
    {
        stride = info->bmiHeader.biWidth;
        if (info->bmiHeader.biHeight > 0)
        {
            bits += (info->bmiHeader.biHeight - 1) * stride;
            stride = -stride;
        }
        ret = stretch_picture( picture ? picture : bits, picture ? size->cx : stride, size,
                               followed.bits, followed.size.cx, &followed.size, &followed.margins );
        for (y = 0; ret && picture && y < size->cy; y++)
        {
            left = right = size->cx;
            if (y >= keep->top && y < keep->bottom)
            {
                left = min( max( keep->left, 0 ), size->cx );
                right = min( max( keep->right, left ), size->cx );
            }
            memcpy( bits + y * stride, picture + y * size->cx, left * sizeof(*bits) );
            memcpy( bits + y * stride + right, picture + y * size->cx + right, (size->cx - right) * sizeof(*bits) );
        }
        SetRect( &surface->bounds, 0, 0, size->cx, size->cy );
    }
    window_surface_unlock( surface );
    free( picture );
    return ret;
}

/* win4wine: the program gives HWND a new size: until each part has painted, also one that
 * does so later on, its surface has the picture there and not white or the old border.
 * What the surface has of the old client area (OLD_RECTS, if it is the same surface)
 * stays: the window keeps it, and child windows that move take their pixels from there. */
void fill_followed_surface( HWND hwnd, struct window_surface *surface, const struct window_rects *old_rects,
                            const struct window_rects *rects )
{
    SIZE size = { rects->visible.right - rects->visible.left, rects->visible.bottom - rects->visible.top };
    RECT keep;

    if (!hwnd || hwnd != followed.hwnd || !followed.bits || followed.old || surface == &dummy_surface) return;
    if (surface->rect.left || surface->rect.top || surface->rect.right < size.cx || surface->rect.bottom < size.cy) return;
    if (!can_stretch( &followed.size, &size, &followed.margins )) return;
    if (old_rects)
    {
        keep = old_rects->client;
        OffsetRect( &keep, -old_rects->visible.left, -old_rects->visible.top );
    }
    draw_followed_picture( surface, &size, old_rects ? &keep : NULL );
}

/*******************************************************************
 *           show_followed_window
 *
 * win4wine: show the window as if WINDOW_RECT were its rectangle (NULL: where the screen
 * has it, with a new picture). The program does not notice.
 */
BOOL show_followed_window( const RECT *window_rect )
{
    struct window_surface *surface;
    struct window_rects rects;
    HWND old_window = sizing_window;
    BOOL ret;
    RECT rect;
    SIZE size;

    if (!followed.hwnd || !followed.bits) return FALSE;
    if (!followed.shown)
    {
        if (!window_rect || EqualRect( window_rect, &followed.rects.window )) return TRUE;
        take_followed_picture();
    }
    else if (window_rect && EqualRect( window_rect, &followed.rects.window )) return TRUE;
    if (!(surface = get_followed_surface( followed.hwnd, &rects ))) return FALSE;
    window_surface_release( surface );
    rect = window_rect ? *window_rect : followed.rects.window;
    get_followed_rects( &rect, &rects );
    size.cx = rects.visible.right - rects.visible.left;
    size.cy = rects.visible.bottom - rects.visible.top;
    if (!can_stretch( &followed.size, &size, &followed.margins )) return FALSE;

    if (!sizing_surface || sizing_surface->rect.right < size.cx || sizing_surface->rect.bottom < size.cy)
    {
        SetRect( &rect, 0, 0, (size.cx + 383) & ~127, (size.cy + 383) & ~127 );
        surface = NULL;
        if (!user_driver->pCreateWindowSurface( followed.hwnd, FALSE, &rect, &surface ) || !surface) return FALSE;
        if (sizing_surface) window_surface_release( sizing_surface );
        sizing_surface = surface;
    }

    sizing_window = followed.hwnd;
    user_driver->pWindowPosChanging( followed.hwnd, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW,
                                     followed.region != 0, &rects );
    ret = draw_followed_picture( sizing_surface, &size, NULL );
    if (ret)
    {
        stretch_surface_shape( sizing_surface, followed.region, followed.clip, &followed.size, &size );
        forget_surface_shape( sizing_surface );
        followed.shown = TRUE;
        followed.rects = rects;
        /* the driver keeps the place and size for the picture, and shows both at once */
        set_followed_size( followed.hwnd, &rects );
        window_surface_flush( sizing_surface );
    }
    sizing_window = old_window;
    return ret;
}

/* win4wine: show what the window has painted since the last picture, if it has */
void update_followed_window(void)
{
    if (followed.hwnd && followed.shown && take_followed_picture()) show_followed_window( NULL );
}

/* win4wine: the window has the size that the screen shows, and has painted: show it itself */
BOOL settle_followed_window(void)
{
    struct window_surface *surface;
    struct window_rects rects;

    if (!followed.shown) return TRUE;
    if (has_paint_pending( followed.hwnd )) return FALSE;
    if (!(surface = get_followed_surface( followed.hwnd, &rects ))) return FALSE;
    if (!EqualRect( &rects.visible, &followed.rects.visible ))
    {
        window_surface_release( surface );
        return FALSE;
    }
    forget_surface_shape( surface );
    window_surface_lock( surface );
    surface->bounds = surface->rect;
    window_surface_unlock( surface );
    followed.shown = FALSE;
    followed.old = TRUE;
    window_surface_flush( surface );
    window_surface_release( surface );
    return TRUE;
}

/* win4wine: from now on show_followed_window sets what the screen shows of HWND; not
 * where the driver cannot tell where the pointer is and do so (Xwayland) */
BOOL start_followed_window( HWND hwnd )
{
    struct window_surface *surface;
    struct window_rects rects;
    POINT pt = {0};
    BOOL ret;

    if (followed.hwnd) return FALSE;
    following_pointer = TRUE;
    ret = user_driver->pGetCursorPos( &pt );
    following_pointer = FALSE;
    if (!ret || !(surface = get_followed_surface( hwnd, &rects ))) return FALSE;
    window_surface_release( surface );
    followed.hwnd = hwnd;
    followed.rects = rects;
    followed.old = TRUE;  /* also when something waits to be painted: the screen shows the same */
    if (take_followed_picture()) return TRUE;
    stop_followed_window();
    return FALSE;
}

/* win4wine: the screen shows the window itself again, in its own size */
void stop_followed_window(void)
{
    struct window_surface *surface;
    struct window_rects rects;
    BOOL shown = followed.shown;
    HWND hwnd = followed.hwnd;

    if (!hwnd) return;
    if (shown && settle_followed_window()) shown = FALSE;
    free( followed.bits );
    if (followed.region) NtGdiDeleteObjectApp( followed.region );
    if (followed.clip) NtGdiDeleteObjectApp( followed.clip );
    memset( &followed, 0, sizeof(followed) );

    /* the window manager has a say again */
    if (!(surface = get_followed_surface( hwnd, &rects ))) return;
    set_followed_size( hwnd, &rects );
    if (shown)
    {
        forget_surface_shape( surface );
        window_surface_lock( surface );
        surface->bounds = surface->rect;
        window_surface_unlock( surface );
        window_surface_flush( surface );
    }
    window_surface_release( surface );
}

/* win4wine: the rectangles that the screen shows HWND with, when it is not at its own */
BOOL get_followed_window_rects( HWND hwnd, struct window_rects *rects )
{
    if (!hwnd || hwnd != followed.hwnd) return FALSE;
    if (followed.shown) *rects = followed.rects;
    return TRUE;
}

/* win4wine: let a window whose border the user drags paint now */
void paint_followed_window( HWND hwnd )
{
    sizing_painter = hwnd;
    NtUserRedrawWindow( hwnd, NULL, 0, RDW_UPDATENOW | RDW_ALLCHILDREN );
    sizing_painter = 0;
    update_followed_window();
}

/* Whether the user drags HWND's border and it is getting its new size: 2 when it
 * gets smaller and the picture in the new size comes before the size, or else 1.
 * 3 when what the screen shows follows the pointer on its own: the driver sets the
 * place, size and picture itself, all at once, until this ends.
 * With HWND 0, whether the pointer only matters while a button is down. */
W32KAPI UINT window_is_sizing( HWND hwnd )
{
    if (!hwnd) return following_pointer;
    if (hwnd != sizing_window && hwnd != followed.hwnd) return 0;
    if (hwnd == followed.hwnd) return 3;
    return sizing_picture_first ? 2 : 1;
}

static BOOL frame_held( struct window_surface *surface )
{
    DWORD now = NtGetTickCount();
    unsigned int i;
    BOOL ret = FALSE;

    pthread_mutex_lock( &held_surfaces_lock );
    for (i = 0; i < HELD_SURFACES && !ret; i++)
        ret = held_frames[i].surface == surface && held_frames[i].count && (int)(now - held_frames[i].until) < 0;
    pthread_mutex_unlock( &held_surfaces_lock );
    return ret;
}

/* Whether SURFACE is held: its window or a child still has to paint. */
static BOOL surface_held( struct window_surface *surface )
{
    DWORD now = NtGetTickCount();
    unsigned int i;
    HWND hwnd = 0;
    UINT msg = 0;
    BOOL expired = FALSE, posted = FALSE;

    pthread_mutex_lock( &held_surfaces_lock );
    for (i = 0; i < HELD_SURFACES; i++)
    {
        if (held_surfaces[i].surface != surface) continue;
        expired = (int)(now - held_surfaces[i].until) >= 0;
        hwnd = held_surfaces[i].hwnd;
        posted = held_surfaces[i].posted;
        break;
    }
    pthread_mutex_unlock( &held_surfaces_lock );
    if (!hwnd) return FALSE;
    if (!expired && (posted || hwnd == sizing_window || hwnd == sizing_painter || has_paint_pending( hwnd ))) return TRUE;

    pthread_mutex_lock( &held_surfaces_lock );
    if (held_surfaces[i].surface == surface)
    {
        if ((msg = held_surfaces[i].msg))
        {
            /* the driver gives the window its new place first */
            held_surfaces[i].msg = 0;
            held_surfaces[i].posted = TRUE;
            held_surfaces[i].until = now + HOLD_POSTED_MS;
        }
        else held_surfaces[i].surface = NULL;
    }
    pthread_mutex_unlock( &held_surfaces_lock );
    return msg && NtUserPostMessage( hwnd, msg, 0, 0 );
}

void window_surface_flush( struct window_surface *surface )
{
    char color_buf[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    char shape_buf[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *color_info = (BITMAPINFO *)color_buf;
    BITMAPINFO *shape_info = (BITMAPINFO *)shape_buf;
    RECT dirty = surface->rect, bounds;
    BOOL flushed = FALSE;
    void *color_bits;

    /* win4wine: the screen shows a picture of the window in another size */
    if (followed.shown && surface->hwnd == followed.hwnd && surface != sizing_surface) return;
    /* the bounds stay dirty, for the flush after its paint */
    if (win4wine_external_shell() && surface != sizing_surface && (frame_held( surface ) || surface_held( surface ))) return;

    window_surface_lock( surface );

    /* align bounds / dirty rect to help with 1bpp shape bitmap updates */
    bounds.left = surface->bounds.left & ~7;
    bounds.top = surface->bounds.top;
    bounds.right = (surface->bounds.right + 7) & ~7;
    bounds.bottom = surface->bounds.bottom;

    OffsetRect( &dirty, -dirty.left, -dirty.top );

    if (intersect_rect( &dirty, &dirty, &bounds ) && (color_bits = window_surface_get_color( surface, color_info )))
    {
        BOOL shape_changed = update_surface_shape( surface, &surface->rect, &dirty, color_info, color_bits );
        void *shape_bits = window_surface_get_shape( surface, shape_info );

        TRACE( "Flushing hwnd %p, surface %p %s, bounds %s, dirty %s\n", surface->hwnd, surface,
               wine_dbgstr_rect( &surface->rect ), wine_dbgstr_rect( &surface->bounds ), wine_dbgstr_rect( &dirty ) );

        if (surface->funcs->flush( surface, &surface->rect, &dirty, color_info, color_bits,
                                   shape_changed, shape_info, shape_bits ))
            reset_bounds( &surface->bounds );
        flushed = TRUE;
    }

    window_surface_unlock( surface );
    /* Windows 7's shell: layered windows over this one blend with its new pixels */
    if (flushed && have_shell_overlays()) blend_shell_overlays( surface );
}

void window_surface_set_layered( struct window_surface *surface, COLORREF color_key, UINT alpha_bits, UINT alpha_mask )
{
    char color_buf[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *color_info = (BITMAPINFO *)color_buf;
    void *color_bits;

    window_surface_lock( surface );
    if ((color_bits = window_surface_get_color( surface, color_info )))
    {
        color_key = get_color_key( color_info, color_key );
        if (color_key != surface->color_key)
        {
            surface->color_key = color_key;
            surface->bounds = surface->rect;
        }
        if (alpha_bits != surface->alpha_bits)
        {
            surface->alpha_bits = alpha_bits;
            surface->bounds = surface->rect;
        }
        if (alpha_mask != surface->alpha_mask)
        {
            surface->alpha_mask = alpha_mask;
            surface->bounds = surface->rect;
        }
    }
    window_surface_unlock( surface );
}

void window_surface_set_clip( struct window_surface *surface, HRGN clip_region )
{
    window_surface_lock( surface );

    if (!clip_region && surface->clip_region)
    {
        TRACE( "hwnd %p, surface %p %s, clearing clip region\n", surface->hwnd, surface,
               wine_dbgstr_rect( &surface->rect ) );

        NtGdiDeleteObjectApp( surface->clip_region );
        surface->clip_region = 0;
        surface->funcs->set_clip( surface, NULL, 0 );
    }
    else if (clip_region && !NtGdiEqualRgn( clip_region, surface->clip_region ))
    {
        static const RECT empty;
        WINEREGION *data;

        TRACE( "hwnd %p, surface %p %s, setting clip region %p\n", surface->hwnd, surface,
               wine_dbgstr_rect( &surface->rect ), clip_region );

        if (!surface->clip_region) surface->clip_region = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        NtGdiCombineRgn( surface->clip_region, clip_region, 0, RGN_COPY );

        if ((data = GDI_GetObjPtr( clip_region, NTGDI_OBJ_REGION )))
        {
            if (!data->numRects) surface->funcs->set_clip( surface, &empty, 1 );
            else surface->funcs->set_clip( surface, data->rects, data->numRects );
            GDI_ReleaseObj( clip_region );
        }
    }

    window_surface_unlock( surface );
}

void window_surface_set_shape( struct window_surface *surface, HRGN shape_region )
{
    window_surface_lock( surface );

    if (!shape_region && surface->shape_region)
    {
        NtGdiDeleteObjectApp( surface->shape_region );
        surface->shape_region = 0;
        surface->bounds = surface->rect;
    }
    else if (shape_region && !NtGdiEqualRgn( shape_region, surface->shape_region ))
    {
        if (!surface->shape_region) surface->shape_region = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        NtGdiCombineRgn( surface->shape_region, shape_region, 0, RGN_COPY );
        surface->bounds = surface->rect;
    }

    window_surface_unlock( surface );

    window_surface_flush( surface );
}

/*******************************************************************
 *           register_window_surface
 *
 * Register a window surface in the global list, possibly replacing another one.
 */
void register_window_surface( struct window_surface *old, struct window_surface *new )
{
    if (old == &dummy_surface) old = NULL;
    if (new == &dummy_surface) new = NULL;
    if (old == new) return;
    pthread_mutex_lock( &surfaces_lock );
    if (old) list_remove( &old->entry );
    if (new) list_add_tail( &window_surfaces, &new->entry );
    pthread_mutex_unlock( &surfaces_lock );
}

/* windows without a surface (OpenGL, Direct3D, embedded ones): their drawing
 * may still wait in the driver, which has nothing else to send it */
static void flush_direct_drawing(void)
{
    if (ReadNoFence( &direct_drawing ) && InterlockedExchange( &direct_drawing, FALSE ))
        user_driver->pFlushDrawing();
}

/*******************************************************************
 *           flush_window_surfaces
 *
 * Flush pending output from all window surfaces.
 */
void flush_window_surfaces( BOOL idle )
{
    static DWORD last_idle;
    DWORD now;
    struct window_surface *surface;
    BOOL flush = FALSE;

    pthread_mutex_lock( &surfaces_lock );
    now = NtGetTickCount();
    if (idle) last_idle = now;
    /* if not idle, we only flush if there's evidence that the app never goes idle */
    else if ((int)(now - last_idle) < 50) goto done;

    LIST_FOR_EACH_ENTRY( surface, &window_surfaces, struct window_surface, entry )
        window_surface_flush( surface );
    flush = TRUE;
done:
    pthread_mutex_unlock( &surfaces_lock );
    if (flush) flush_direct_drawing();
}

/*******************************************************************
 *           flush_painted_window_surfaces
 *
 * win4wine: flush the surfaces as before a wait, except those of windows that
 * still have to paint, which would be shown half painted.
 */
void flush_painted_window_surfaces(void)
{
    struct window_surface *surface;

    pthread_mutex_lock( &surfaces_lock );
    LIST_FOR_EACH_ENTRY( surface, &window_surfaces, struct window_surface, entry )
    {
        if (IsRectEmpty( &surface->bounds )) continue;
        if (!has_paint_pending( surface->hwnd )) window_surface_flush( surface );
    }
    pthread_mutex_unlock( &surfaces_lock );
    flush_direct_drawing();
}

/***********************************************************************
 *           dump_rdw_flags
 */
static void dump_rdw_flags(UINT flags)
{
    TRACE("flags:");
    if (flags & RDW_INVALIDATE) TRACE(" RDW_INVALIDATE");
    if (flags & RDW_INTERNALPAINT) TRACE(" RDW_INTERNALPAINT");
    if (flags & RDW_ERASE) TRACE(" RDW_ERASE");
    if (flags & RDW_VALIDATE) TRACE(" RDW_VALIDATE");
    if (flags & RDW_NOINTERNALPAINT) TRACE(" RDW_NOINTERNALPAINT");
    if (flags & RDW_NOERASE) TRACE(" RDW_NOERASE");
    if (flags & RDW_NOCHILDREN) TRACE(" RDW_NOCHILDREN");
    if (flags & RDW_ALLCHILDREN) TRACE(" RDW_ALLCHILDREN");
    if (flags & RDW_UPDATENOW) TRACE(" RDW_UPDATENOW");
    if (flags & RDW_ERASENOW) TRACE(" RDW_ERASENOW");
    if (flags & RDW_FRAME) TRACE(" RDW_FRAME");
    if (flags & RDW_NOFRAME) TRACE(" RDW_NOFRAME");

#define RDW_FLAGS \
    (RDW_INVALIDATE | \
     RDW_INTERNALPAINT | \
     RDW_ERASE | \
     RDW_VALIDATE | \
     RDW_NOINTERNALPAINT | \
     RDW_NOERASE | \
     RDW_NOCHILDREN | \
     RDW_ALLCHILDREN | \
     RDW_UPDATENOW | \
     RDW_ERASENOW | \
     RDW_FRAME | \
     RDW_NOFRAME)

    if (flags & ~RDW_FLAGS) TRACE(" %04x", flags & ~RDW_FLAGS);
    TRACE("\n");
#undef RDW_FLAGS
}

/***********************************************************************
 *           forget_visible_region
 *
 * The visible region kept for a DC is no longer right. Must be called with the user lock held.
 */
static void forget_visible_region( struct dce *dce )
{
    if (dce->vis_rgn) NtGdiDeleteObjectApp( dce->vis_rgn );
    dce->vis_rgn = 0;
    dce->vis_change++;  /* an answer being fetched by another thread is not kept either */
}

/***********************************************************************
 *           forget_visible_regions
 *
 * Changes that invalidate_dce() is not called for: styles, parents, destroyed windows.
 */
void forget_visible_regions(void)
{
    InterlockedIncrement( &vis_rgn_serial );
}

/***********************************************************************
 *           take_paint_visible_region
 *
 * Get the visible region that came with the update region, if it is for this DC
 * and nothing has changed since. Must be called with the user lock held.
 */
static HRGN take_paint_visible_region( HWND hwnd, UINT flags, HWND top, LONG serial, UINT child_serial )
{
    const UINT mask = DCX_WINDOW | DCX_PARENTCLIP | DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN;
    HRGN rgn = paint_visible.rgn;

    if (!rgn || paint_visible.hwnd != hwnd || paint_visible.top != top || paint_visible.serial != serial ||
        paint_visible.child_serial != child_serial || paint_visible.flags != (flags & mask)) return 0;
    paint_visible.rgn = 0;
    return rgn;
}

/***********************************************************************
 *           update_visible_region
 *
 * Set the visible region and X11 drawable for the DC associated to
 * a given window.
 */
static void update_visible_region( struct dce *dce )
{
    struct window_surface *surface = NULL;
    NTSTATUS status = STATUS_SUCCESS;
    HRGN vis_rgn = 0;
    HWND top_win = 0;
    DWORD flags = dce->flags;
    DWORD paint_flags = 0;
    size_t size = 4096;  /* 256 rectangles: a visible region cut by a shaped window fits, so one request */
    RECT win_rect, top_rect;
    WND *win;
    UINT serial = 0, child_serial = 0;
    LONG all_serial = 0;
    BOOL keep = FALSE, kept = FALSE;
    HWND top = 0;

    /* don't clip siblings if using parent clip region */
    if (flags & DCX_PARENTCLIP) flags &= ~DCX_CLIPSIBLINGS;

    /* win4wine: BeginPaint, erasing and WM_NCPAINT each take a DC with another
     * clip region; the visible region is the same until a window changes */
    if (win4wine_external_shell() && dce->hwnd != get_desktop_window() && is_current_process_window( dce->hwnd ))
    {
        top = NtUserGetAncestor( dce->hwnd, GA_ROOT );
        all_serial = ReadAcquire( &vis_rgn_serial );
        if ((keep = get_foreign_child_serial( top, &child_serial )))
        {
            user_lock();
            if (dce->vis_rgn && dce->vis_hwnd == dce->hwnd && dce->vis_flags == flags && dce->vis_top == top &&
                dce->vis_child_serial == child_serial && dce->vis_serial == all_serial)
            {
                vis_rgn = NtGdiCreateRectRgn( 0, 0, 0, 0 );
                NtGdiCombineRgn( vis_rgn, dce->vis_rgn, 0, RGN_COPY );
                top_win  = dce->vis_top;
                win_rect = dce->vis_win_rect;
                top_rect = dce->vis_top_rect;
                kept = TRUE;
            }
            else
            {
                forget_visible_region( dce );
                if ((vis_rgn = take_paint_visible_region( dce->hwnd, flags, top, all_serial, child_serial )))
                {
                    top_win  = top;
                    win_rect = paint_visible.win_rect;
                    top_rect = paint_visible.top_rect;
                }
            }
            serial = dce->vis_change;
            user_unlock();
        }
    }

    /* fetch the visible region from the server */
    if (!vis_rgn) do
    {
        RGNDATA *data = malloc( sizeof(*data) + size - 1 );
        if (!data) return;

        SERVER_START_REQ( get_visible_region )
        {
            req->window  = wine_server_user_handle( dce->hwnd );
            req->flags   = flags;
            wine_server_set_reply( req, data->Buffer, size );
            if (!(status = wine_server_call( req )))
            {
                size_t reply_size = wine_server_reply_size( reply );
                data->rdh.dwSize   = sizeof(data->rdh);
                data->rdh.iType    = RDH_RECTANGLES;
                data->rdh.nCount   = reply_size / sizeof(RECT);
                data->rdh.nRgnSize = reply_size;
                vis_rgn = NtGdiExtCreateRegion( NULL, data->rdh.dwSize + data->rdh.nRgnSize, data );
                top_win     = wine_server_ptr_handle( reply->top_win );
                win_rect    = wine_server_get_rect( reply->win_rect );
                top_rect    = wine_server_get_rect( reply->top_rect );
                paint_flags = reply->paint_flags;
            }
            else size = reply->total_size;
        }
        SERVER_END_REQ;
        free( data );
    } while (status == STATUS_BUFFER_OVERFLOW);

    if (status || !vis_rgn) return;

    if (keep && !kept && top_win == top && !(paint_flags & SET_WINPOS_PIXEL_FORMAT))
    {
        HRGN copy = NtGdiCreateRectRgn( 0, 0, 0, 0 );

        NtGdiCombineRgn( copy, vis_rgn, 0, RGN_COPY );
        user_lock();
        if (dce->vis_change == serial)
        {
            if (dce->vis_rgn) NtGdiDeleteObjectApp( dce->vis_rgn );
            dce->vis_rgn          = copy;
            dce->vis_hwnd         = dce->hwnd;
            dce->vis_flags        = flags;
            dce->vis_serial       = all_serial;
            dce->vis_child_serial = child_serial;
            dce->vis_top          = top_win;
            dce->vis_win_rect     = win_rect;
            dce->vis_top_rect     = top_rect;
            copy = 0;
        }
        user_unlock();
        if (copy) NtGdiDeleteObjectApp( copy );
    }

    /* Windows reads the screen through the DC of a top-level window that is not shown
     * yet, while its empty visible region keeps drawing out. Wine read the window's own
     * unmapped X window (black). See also copy_screen_to_new_surface. */
    if (win4wine_external_shell() && top_win && top_win != get_desktop_window() &&
        !(get_window_long( top_win, GWL_STYLE ) & (WS_VISIBLE | WS_CHILD)))
    {
        UINT dpi = get_dpi_for_window( top_win );
        RECT screen = map_rect_virt_to_raw( get_virtual_screen_rect( 0, MDT_DEFAULT ), dpi ), empty;
        RECT window_rect = map_rect_virt_to_raw( win_rect, dpi );

        user_driver->pGetDC( dce->hdc, dce->hwnd, get_desktop_window(), &window_rect, &screen, flags );
        if (dce->clip_rgn) NtGdiCombineRgn( vis_rgn, vis_rgn, dce->clip_rgn,
                                            (flags & DCX_INTERSECTRGN) ? RGN_AND : RGN_DIFF );
        SetRectEmpty( &empty );
        set_visible_region( dce->hdc, vis_rgn, &win_rect, &empty, NULL, dpi, get_win_monitor_scale( top_win ) );
        return;
    }

    if (dce->clip_rgn) NtGdiCombineRgn( vis_rgn, vis_rgn, dce->clip_rgn,
                                        (flags & DCX_INTERSECTRGN) ? RGN_AND : RGN_DIFF );

    /* don't use a surface to paint the client area of OpenGL windows */
    if (!(paint_flags & SET_WINPOS_PIXEL_FORMAT && user_driver->dc_funcs.pPutImage) || (flags & DCX_WINDOW))
    {
        win = get_win_ptr( top_win );
        if (win && win != WND_DESKTOP && win != WND_OTHER_PROCESS)
        {
            surface = win->surface;
            if (surface) window_surface_add_ref( surface );
            release_win_ptr( win );
        }
    }

    dce->direct = !surface;
    if (surface)
    {
        user_driver->pGetDC( dce->hdc, dce->hwnd, top_win, &win_rect, &top_rect, flags );
        set_visible_region( dce->hdc, vis_rgn, &win_rect, &top_rect, surface, 0, no_dpi );
        window_surface_release( surface );
    }
    else
    {
        struct ratio scale = get_win_monitor_scale( top_win );
        RECT window_rect, toplevel_rect;
        UINT dpi;

        dpi = get_dpi_for_window( top_win );

        window_rect = map_rect_virt_to_raw( win_rect, dpi );
        toplevel_rect = map_rect_virt_to_raw( top_rect, dpi );
        user_driver->pGetDC( dce->hdc, dce->hwnd, top_win, &window_rect, &toplevel_rect, flags );

        SetRectEmpty( &top_rect );
        set_visible_region( dce->hdc, vis_rgn, &win_rect, &top_rect, NULL, dpi, scale );
    }
}

/***********************************************************************
 *           release_dce
 */
static void release_dce( struct dce *dce )
{
    if (!dce->hwnd) return;  /* already released */

    forget_visible_region( dce );
    set_visible_region( dce->hdc, 0, &dummy_surface.rect, &dummy_surface.rect, &dummy_surface, 0, no_dpi );
    user_driver->pReleaseDC( dce->hwnd, dce->hdc );

    if (dce->clip_rgn) NtGdiDeleteObjectApp( dce->clip_rgn );
    dce->clip_rgn = 0;
    dce->hwnd     = 0;
    dce->flags   &= DCX_CACHE;
}

/***********************************************************************
 *           delete_clip_rgn
 */
static void delete_clip_rgn( struct dce *dce )
{
    if (!dce->clip_rgn) return;  /* nothing to do */

    dce->flags &= ~(DCX_EXCLUDERGN | DCX_INTERSECTRGN);
    NtGdiDeleteObjectApp( dce->clip_rgn );
    dce->clip_rgn = 0;

    /* make it dirty so that the vis rgn gets recomputed next time */
    set_dce_flags( dce->hdc, DCHF_INVALIDATEVISRGN );
}

/***********************************************************************
 *           delete_dce
 */
BOOL delete_dce( struct dce *dce )
{
    BOOL ret = TRUE;

    TRACE( "hdc = %p\n", dce->hdc );

    user_lock();
    if (!(dce->flags & DCX_CACHE))
    {
        WARN("Application trying to delete an owned DC %p\n", dce->hdc);
        ret = FALSE;
    }
    else
    {
        list_remove( &dce->entry );
        if (dce->clip_rgn) NtGdiDeleteObjectApp( dce->clip_rgn );
        if (dce->vis_rgn) NtGdiDeleteObjectApp( dce->vis_rgn );
        free( dce );
    }
    user_unlock();
    return ret;
}

/***********************************************************************
 *           update_dc
 *
 * Make sure the DC vis region is up to date.
 * This function may need user lock so the GDI lock should _not_
 * be held when calling it.
 */
void update_dc( DC *dc )
{
    if (!dc->dirty) return;
    dc->dirty = 0;
    if (dc->dce)
    {
        if (dc->dce->count) update_visible_region( dc->dce );
        else /* non-fatal but shouldn't happen */
            WARN("DC is not in use!\n");
    }
}

/***********************************************************************
 *           alloc_dce
 *
 * Allocate a new DCE.
 */
static struct dce *alloc_dce(void)
{
    struct dce *dce;

    if (!(dce = malloc( sizeof(*dce) ))) return NULL;
    if (!(dce->hdc = NtGdiOpenDCW( NULL, NULL, NULL, 0, TRUE, 0, NULL, NULL )))
    {
        free( dce );
        return 0;
    }
    dce->hwnd      = 0;
    dce->clip_rgn  = 0;
    dce->flags     = 0;
    dce->count     = 1;
    dce->vis_rgn    = 0;
    dce->vis_change = 0;
    dce->direct     = FALSE;

    set_dc_dce( dce->hdc, dce );
    return dce;
}

/***********************************************************************
 *           get_window_dce
 */
static struct dce *get_window_dce( HWND hwnd )
{
    struct dce *dce;
    WND *win = get_win_ptr( hwnd );

    if (!win || win == WND_OTHER_PROCESS || win == WND_DESKTOP) return NULL;

    dce = win->dce;
    if (!dce && (dce = get_class_dce( win->class )))
    {
        win->dce = dce;
        dce->count++;
    }
    release_win_ptr( win );

    if (!dce)  /* try to allocate one */
    {
        struct dce *dce_to_free = NULL;
        LONG class_style = get_class_long( hwnd, GCL_STYLE, FALSE );

        if (class_style & CS_CLASSDC)
        {
            if (!(dce = alloc_dce())) return NULL;

            win = get_win_ptr( hwnd );
            if (win && win != WND_OTHER_PROCESS && win != WND_DESKTOP)
            {
                if (win->dce)  /* another thread beat us to it */
                {
                    dce_to_free = dce;
                    dce = win->dce;
                }
                else if ((win->dce = set_class_dce( win->class, dce )) != dce)
                {
                    dce_to_free = dce;
                    dce = win->dce;
                    dce->count++;
                }
                else
                {
                    dce->count++;
                    list_add_tail( &dce_list, &dce->entry );
                }
                release_win_ptr( win );
            }
            else dce_to_free = dce;
        }
        else if (class_style & CS_OWNDC)
        {
            if (!(dce = alloc_dce())) return NULL;

            win = get_win_ptr( hwnd );
            if (win && win != WND_OTHER_PROCESS && win != WND_DESKTOP)
            {
                if (win->dwStyle & WS_CLIPCHILDREN) dce->flags |= DCX_CLIPCHILDREN;
                if (win->dwStyle & WS_CLIPSIBLINGS) dce->flags |= DCX_CLIPSIBLINGS;
                if (win->dce)  /* another thread beat us to it */
                {
                    dce_to_free = dce;
                    dce = win->dce;
                }
                else
                {
                    win->dce = dce;
                    dce->hwnd = hwnd;
                    list_add_tail( &dce_list, &dce->entry );
                }
                release_win_ptr( win );
            }
            else dce_to_free = dce;
        }

        if (dce_to_free)
        {
            set_dc_dce( dce_to_free->hdc, NULL );
            NtGdiDeleteObjectApp( dce_to_free->hdc );
            free( dce_to_free );
            if (dce_to_free == dce)
                dce = NULL;
        }
    }
    return dce;
}

/***********************************************************************
 *           free_dce
 *
 * Free a class or window DCE.
 */
void free_dce( struct dce *dce, HWND hwnd, struct list *drawables )
{
    struct dce *dce_to_free = NULL;

    forget_visible_regions();
    user_lock();

    if (dce)
    {
        if (!--dce->count)
        {
            release_dce( dce );
            list_remove( &dce->entry );
            dce_to_free = dce;
        }
        else if (dce->hwnd == hwnd)
        {
            release_dce( dce );
        }
    }

    /* now check for cache DCEs */

    if (hwnd)
    {
        LIST_FOR_EACH_ENTRY( dce, &dce_list, struct dce, entry )
        {
            if (dce->hwnd != hwnd) continue;
            if (!(dce->flags & DCX_CACHE)) break;

            release_dce( dce );
            if (dce->count)
            {
                WARN( "GetDC() without ReleaseDC() for window %p\n", hwnd );
                dce->count = 0;
                set_dc_pixel_format_internal( dce->hdc, 0, drawables );
                set_dce_flags( dce->hdc, DCHF_DISABLEDC );
            }
        }
    }

    user_unlock();

    if (dce_to_free)
    {
        set_dc_dce( dce_to_free->hdc, NULL );
        NtGdiDeleteObjectApp( dce_to_free->hdc );
        free( dce_to_free );
    }
}

BOOL is_cache_dc( HDC hdc )
{
    BOOL ret = FALSE;
    struct dce *dce;

    user_lock();
    if ((dce = get_dc_dce( hdc ))) ret = !!(dce->flags & DCX_CACHE);
    user_unlock();

    return ret;
}

/***********************************************************************
 *           make_dc_dirty
 *
 * Mark the associated DC as dirty to force a refresh of the visible region
 */
static void make_dc_dirty( struct dce *dce )
{
    if (!dce->count)
    {
        /* Don't bother with visible regions of unused DCEs */
        TRACE("purged %p hwnd %p\n", dce->hdc, dce->hwnd);
        release_dce( dce );
    }
    else
    {
        /* Set dirty bits in the hDC and DCE structs */
        TRACE("fixed up %p hwnd %p\n", dce->hdc, dce->hwnd);
        forget_visible_region( dce );
        set_dce_flags( dce->hdc, DCHF_INVALIDATEVISRGN );
    }
}

/***********************************************************************
 *           invalidate_dce
 *
 * It is called from SetWindowPos() - we have to
 * mark as dirty all busy DCEs for windows that have pWnd->parent as
 * an ancestor and whose client rect intersects with specified update
 * rectangle. In addition, pWnd->parent DCEs may need to be updated if
 * DCX_CLIPCHILDREN flag is set.
 */
void invalidate_dce( WND *win, const RECT *old_rect )
{
    UINT context;
    struct dce *dce;

    if (paint_visible.rgn) NtGdiDeleteObjectApp( paint_visible.rgn );
    paint_visible.rgn = 0;
    paint_visible.change++;

    if (!win->parent) return;

    context = set_thread_dpi_awareness_context( get_window_dpi_awareness_context( win->handle ) );

    TRACE( "%p parent %p, old_rect %s\n", win->handle, win->parent, wine_dbgstr_rect( old_rect ) );

    /* walk all DCEs and fixup non-empty entries */

    LIST_FOR_EACH_ENTRY( dce, &dce_list, struct dce, entry )
    {
        if (!dce->hwnd) continue;

        TRACE( "%p: hwnd %p dcx %08x %s %s\n", dce->hdc, dce->hwnd, dce->flags,
               (dce->flags & DCX_CACHE) ? "Cache" : "Owned", dce->count ? "InUse" : "" );

        if ((dce->hwnd == win->parent) && !(dce->flags & DCX_CLIPCHILDREN))
            continue;  /* child window positions don't bother us */

        /* if DCE window is a child of hwnd, it has to be invalidated */
        if (dce->hwnd == win->handle || is_child( win->handle, dce->hwnd ))
        {
            make_dc_dirty( dce );
            continue;
        }

        /* otherwise check if the window rectangle intersects this DCE window */
        if (win->parent == dce->hwnd || is_child( win->parent, dce->hwnd ))
        {
            RECT tmp, new_window_rect, old_window_rect;
            struct window_rects rects;

            /* get the parent client-relative old/new window rects */
            get_window_rects( win->handle, COORDS_PARENT, &rects, get_thread_dpi() );
            old_window_rect = old_rect ? *old_rect : rects.window;
            new_window_rect = rects.window;

            /* get the DCE window rect in client-relative coordinates */
            get_window_rects( dce->hwnd, COORDS_CLIENT, &rects, get_thread_dpi() );
            if (win->parent != dce->hwnd)
            {
                /* map the window rects from parent client-relative to DCE window client-relative coordinates */
                map_window_points( win->parent, dce->hwnd, (POINT *)&new_window_rect, 2, get_thread_dpi() );
                map_window_points( win->parent, dce->hwnd, (POINT *)&old_window_rect, 2, get_thread_dpi() );
            }

            /* check if any of the window rects intersects with the DCE window rect */
            if (intersect_rect( &tmp, &rects.window, &old_window_rect )) make_dc_dirty( dce );
            else if (intersect_rect( &tmp, &rects.window, &new_window_rect )) make_dc_dirty( dce );
        }
    }
    set_thread_dpi_awareness_context( context );
}

/***********************************************************************
 *           release_dc
 */
static INT release_dc( HWND hwnd, HDC hdc, BOOL end_paint )
{
    struct list drawables = LIST_INIT( drawables );
    struct dce *dce;
    BOOL ret = FALSE, foreign = FALSE;

    TRACE( "%p %p\n", hwnd, hdc );

    user_lock();
    dce = get_dc_dce( hdc );
    if (dce && dce->count && dce->hwnd)
    {
        if (dce->direct) InterlockedExchange( &direct_drawing, TRUE );
        if (!(dce->flags & DCX_NORESETATTRS)) set_dce_flags( dce->hdc, DCHF_RESETDC );
        if (end_paint || (dce->flags & DCX_CACHE)) delete_clip_rgn( dce );
        if (dce->flags & DCX_CACHE)
        {
            dce->count = 0;
            set_dc_pixel_format_internal( hdc, 0, &drawables );
            set_dce_flags( dce->hdc, DCHF_DISABLEDC );
            foreign = (win4wine_shell() == WIN4WINE_SHELL_WIN7 || win4wine_shell() == WIN4WINE_SHELL_XP ||
                       win4wine_shell() == WIN4WINE_SHELL_WIN2K) && dce->hwnd == hwnd;
        }
        ret = TRUE;
    }
    user_unlock();

    /* win4wine: a child of another process's window, as a screen saver's
     * preview, paints straight on that window's X window: no window surface
     * flushes it, so the driver must (X11DRV_ReleaseDC) */
    if (foreign)
    {
        DWORD process;
        HWND top = NtUserGetAncestor( hwnd, GA_ROOT );

        if (top && top != hwnd && get_window_thread( top, &process ) && process != GetCurrentProcessId())
            user_driver->pReleaseDC( hwnd, hdc );
    }

    release_opengl_drawables( &drawables );
    return ret;
}

/***********************************************************************
 *           NtUserGetDCEx (win32u.@)
 */
HDC WINAPI NtUserGetDCEx( HWND hwnd, HRGN clip_rgn, DWORD flags )
{
    const DWORD clip_flags = DCX_PARENTCLIP | DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN | DCX_WINDOW;
    const DWORD user_flags = clip_flags | DCX_NORESETATTRS; /* flags that can be set by user */
    BOOL update_vis_rgn = TRUE;
    struct dce *dce;
    HWND parent;
    DWORD window_style = get_window_long( hwnd, GWL_STYLE );

    if (!hwnd) hwnd = get_desktop_window();
    else hwnd = get_full_window_handle( hwnd );

    TRACE( "hwnd %p, clip_rgn %p, flags %08x\n", hwnd, clip_rgn, flags );

    if (!is_window(hwnd)) return 0;

    /* fixup flags */

    if (flags & (DCX_WINDOW | DCX_PARENTCLIP)) flags |= DCX_CACHE;

    if (flags & DCX_USESTYLE)
    {
        flags &= ~(DCX_CLIPCHILDREN | DCX_CLIPSIBLINGS | DCX_PARENTCLIP);

        if (window_style & WS_CLIPSIBLINGS) flags |= DCX_CLIPSIBLINGS;

        if (!(flags & DCX_WINDOW))
        {
            if (get_class_long( hwnd, GCL_STYLE, FALSE ) & CS_PARENTDC) flags |= DCX_PARENTCLIP;

            if (window_style & WS_CLIPCHILDREN && !(window_style & WS_MINIMIZE))
                flags |= DCX_CLIPCHILDREN;
        }
    }

    if (flags & DCX_WINDOW) flags &= ~DCX_CLIPCHILDREN;

    parent = NtUserGetAncestor( hwnd, GA_PARENT );
    if (!parent || (parent == get_desktop_window()))
        flags = (flags & ~DCX_PARENTCLIP) | DCX_CLIPSIBLINGS;

    /* it seems parent clip is ignored when clipping siblings or children */
    if (flags & (DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN)) flags &= ~DCX_PARENTCLIP;

    if( flags & DCX_PARENTCLIP )
    {
        DWORD parent_style = get_window_long( parent, GWL_STYLE );
        if( (window_style & WS_VISIBLE) && (parent_style & WS_VISIBLE) )
        {
            flags &= ~DCX_CLIPCHILDREN;
            if (parent_style & WS_CLIPSIBLINGS) flags |= DCX_CLIPSIBLINGS;
        }
    }

    /* find a suitable DCE */

    if ((flags & DCX_CACHE) || !(dce = get_window_dce( hwnd )))
    {
        struct dce *dceEmpty = NULL, *dceUnused = NULL, *found = NULL;
        unsigned int count = 0;

        /* Strategy: First, we attempt to find a non-empty but unused DCE with
         * compatible flags. Next, we look for an empty entry. If the cache is
         * full we have to purge one of the unused entries.
         */
        user_lock();
        LIST_FOR_EACH_ENTRY( dce, &dce_list, struct dce, entry )
        {
            if (!(dce->flags & DCX_CACHE)) break;
            count++;
            if (dce->count) continue;
            dceUnused = dce;
            if (!dce->hwnd) dceEmpty = dce;
            else if ((dce->hwnd == hwnd) && !((dce->flags ^ flags) & clip_flags))
            {
                TRACE( "found valid %p hwnd %p, flags %08x\n", dce->hdc, hwnd, dce->flags );
                found = dce;
                update_vis_rgn = FALSE;
                break;
            }
        }
        if (!found) found = dceEmpty;
        if (!found && count >= DCE_CACHE_SIZE) found = dceUnused;

        dce = found;
        if (dce)
        {
            dce->count = 1;
            set_dce_flags( dce->hdc, DCHF_ENABLEDC );
        }
        user_unlock();

        /* if there's no dce empty or unused, allocate a new one */
        if (!dce)
        {
            if (!(dce = alloc_dce())) return 0;
            dce->flags = DCX_CACHE;
            user_lock();
            list_add_head( &dce_list, &dce->entry );
            user_unlock();
        }
    }
    else
    {
        flags |= DCX_NORESETATTRS;
        if (dce->hwnd != hwnd)
        {
            /* we should free dce->clip_rgn here, but Windows apparently doesn't */
            dce->flags &= ~(DCX_EXCLUDERGN | DCX_INTERSECTRGN);
            dce->clip_rgn = 0;
        }
        else update_vis_rgn = FALSE; /* updated automatically, via DCHook() */
    }

    if (flags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN))
    {
        /* if the extra clip region has changed, get rid of the old one */
        if (dce->clip_rgn != clip_rgn || ((flags ^ dce->flags) & (DCX_INTERSECTRGN | DCX_EXCLUDERGN)))
            delete_clip_rgn( dce );
        dce->clip_rgn = clip_rgn;
        if (!dce->clip_rgn) dce->clip_rgn = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        dce->flags |= flags & (DCX_INTERSECTRGN | DCX_EXCLUDERGN);
        update_vis_rgn = TRUE;
    }

    if (get_window_long( hwnd, GWL_EXSTYLE ) & WS_EX_LAYOUTRTL)
        NtGdiSetLayout( dce->hdc, -1, LAYOUT_RTL );

    dce->hwnd = hwnd;
    dce->flags = (dce->flags & ~user_flags) | (flags & user_flags);

    /* cross-process invalidation is not supported yet, so always update the vis rgn */
    if (!is_current_process_window( hwnd )) update_vis_rgn = TRUE;

    if (set_dce_flags( dce->hdc, DCHF_VALIDATEVISRGN )) update_vis_rgn = TRUE;  /* DC was dirty */

    if (update_vis_rgn) update_visible_region( dce );

    TRACE( "(%p,%p,0x%x): returning %p%s\n", hwnd, clip_rgn, flags, dce->hdc,
           update_vis_rgn ? " (updated)" : "" );
    return dce->hdc;
}

/***********************************************************************
 *           NtUserReleaseDC (win32u.@)
 */
INT WINAPI NtUserReleaseDC( HWND hwnd, HDC hdc )
{
    return release_dc( hwnd, hdc, FALSE );
}

/***********************************************************************
 *           NtUserGetDC (win32u.@)
 */
HDC WINAPI NtUserGetDC( HWND hwnd )
{
    if (!hwnd) return NtUserGetDCEx( 0, 0, DCX_CACHE | DCX_WINDOW );
    return NtUserGetDCEx( hwnd, 0, DCX_USESTYLE );
}

/***********************************************************************
 *           NtUserGetWindowDC (win32u.@)
 */
HDC WINAPI NtUserGetWindowDC( HWND hwnd )
{
    return NtUserGetDCEx( hwnd, 0, DCX_USESTYLE | DCX_WINDOW );
}

/**********************************************************************
 *           NtUserWindowFromDC (win32u.@)
 */
HWND WINAPI NtUserWindowFromDC( HDC hdc )
{
    struct dce *dce;
    HWND hwnd = 0;

    user_lock();
    dce = get_dc_dce( hdc );
    if (dce) hwnd = dce->hwnd;
    user_unlock();
    return hwnd;
}

/***********************************************************************
 *           get_update_region
 *
 * Return update region (in screen coordinates) for a window.
 */
static HRGN get_update_region( HWND hwnd, UINT *flags, HWND *child )
{
    HRGN hrgn = 0, visible = 0;
    NTSTATUS status;
    RGNDATA *data;
    size_t size = 256;
    HWND top = 0, top_win = 0, vis_hwnd = 0;
    UINT req_flags = *flags, vis_flags = 0, child_serial = 0, change = 0;
    RECT win_rect, top_rect;
    LONG serial = 0;

    /* win4wine: the window's DC is taken next, which needs its visible region */
    if ((req_flags & UPDATE_ERASE) && win4wine_external_shell() && hwnd != get_desktop_window() &&
        is_current_process_window( hwnd ))
    {
        top = NtUserGetAncestor( hwnd, GA_ROOT );
        serial = ReadAcquire( &vis_rgn_serial );
        if (get_foreign_child_serial( top, &child_serial ))
        {
            user_lock();
            change = paint_visible.change;
            user_unlock();
            req_flags |= UPDATE_VISIBLE;
            size = 512;
        }
    }

    do
    {
        if (!(data = malloc( sizeof(*data) + size - 1 )))
        {
            RtlSetLastWin32Error( ERROR_OUTOFMEMORY );
            return 0;
        }

        SERVER_START_REQ( get_update_region )
        {
            req->window     = wine_server_user_handle( hwnd );
            req->from_child = wine_server_user_handle( child ? *child : 0 );
            req->flags      = req_flags;
            wine_server_set_reply( req, data->Buffer, size );
            if (!(status = wine_server_call( req )))
            {
                size_t reply_size = wine_server_reply_size( reply ), update_size = reply_size;

                if (reply->top_win) update_size = min( reply->total_size, reply_size );
                data->rdh.dwSize   = sizeof(data->rdh);
                data->rdh.iType    = RDH_RECTANGLES;
                data->rdh.nCount   = update_size / sizeof(RECT);
                data->rdh.nRgnSize = update_size;
                hrgn = NtGdiExtCreateRegion( NULL, data->rdh.dwSize + data->rdh.nRgnSize, data );
                vis_hwnd = wine_server_ptr_handle( reply->child );
                if (reply->top_win)
                {
                    reply_size -= update_size;
                    memmove( data->Buffer, data->Buffer + update_size, reply_size );
                    data->rdh.nCount   = reply_size / sizeof(RECT);
                    data->rdh.nRgnSize = reply_size;
                    visible   = NtGdiExtCreateRegion( NULL, data->rdh.dwSize + data->rdh.nRgnSize, data );
                    vis_flags = reply->vis_flags;
                    top_win   = wine_server_ptr_handle( reply->top_win );
                    win_rect  = wine_server_get_rect( reply->win_rect );
                    top_rect  = wine_server_get_rect( reply->top_rect );
                }
                if (child) *child = vis_hwnd;
                *flags = reply->flags;
            }
            else size = reply->total_size + (req_flags & UPDATE_VISIBLE ? 256 : 0);
        }
        SERVER_END_REQ;
        free( data );
    } while (status == STATUS_BUFFER_OVERFLOW);

    if (visible)
    {
        user_lock();
        if (top_win == top && paint_visible.change == change)
        {
            HRGN old = paint_visible.rgn;

            paint_visible.rgn          = visible;
            paint_visible.hwnd         = vis_hwnd;
            paint_visible.top          = top;
            paint_visible.flags        = vis_flags;
            paint_visible.serial       = serial;
            paint_visible.child_serial = child_serial;
            paint_visible.win_rect     = win_rect;
            paint_visible.top_rect     = top_rect;
            visible = old;
        }
        user_unlock();
        if (visible) NtGdiDeleteObjectApp( visible );
    }

    if (status) RtlSetLastWin32Error( RtlNtStatusToDosError(status) );
    return hrgn;
}

/***********************************************************************
 *           redraw_window_rects
 *
 * Redraw part of a window.
 */
static BOOL redraw_window_rects( HWND hwnd, UINT flags, const RECT *rects, UINT count )
{
    BOOL ret;

    if (!(flags & (RDW_INVALIDATE|RDW_VALIDATE|RDW_INTERNALPAINT|RDW_NOINTERNALPAINT)))
        return TRUE;  /* nothing to do */
    if (hwnd && is_window_hidden( hwnd )) return TRUE;  /* the server would do nothing */

    SERVER_START_REQ( redraw_window )
    {
        req->window = wine_server_user_handle( hwnd );
        req->flags  = flags;
        wine_server_add_data( req, rects, count * sizeof(RECT) );
        ret = !wine_server_call_err( req );
    }
    SERVER_END_REQ;
    return ret;
}

/***********************************************************************
 *           get_update_flags
 *
 * Get only the update flags, not the update region.
 */
static BOOL get_update_flags( HWND hwnd, HWND *child, UINT *flags )
{
    BOOL ret;

    SERVER_START_REQ( get_update_region )
    {
        req->window     = wine_server_user_handle( hwnd );
        req->from_child = wine_server_user_handle( child ? *child : 0 );
        req->flags      = *flags | UPDATE_NOREGION;
        if ((ret = !wine_server_call_err( req )))
        {
            if (child) *child = wine_server_ptr_handle( reply->child );
            *flags = reply->flags;
        }
    }
    SERVER_END_REQ;
    return ret;
}

/***********************************************************************
 *           send_ncpaint
 *
 * Send a WM_NCPAINT message if needed, and return the resulting update region (in screen coords).
 * Helper for erase_now and BeginPaint.
 */
static HRGN send_ncpaint( HWND hwnd, HWND *child, UINT *flags )
{
    HRGN whole_rgn = get_update_region( hwnd, flags, child );
    HRGN client_rgn = 0;
    DWORD style;

    if (child) hwnd = *child;

    if (hwnd == get_desktop_window()) return whole_rgn;

    if (whole_rgn)
    {
        struct window_rects rects;
        UINT context;
        RECT update;
        INT type;

        context = set_thread_dpi_awareness_context( get_window_dpi_awareness_context( hwnd ));

        /* check if update rgn overlaps with nonclient area */
        type = NtGdiGetRgnBox( whole_rgn, &update );
        get_window_rects( hwnd, COORDS_SCREEN, &rects, get_thread_dpi() );

        if ((*flags & UPDATE_NONCLIENT) ||
            update.left < rects.client.left || update.top < rects.client.top ||
            update.right > rects.client.right || update.bottom > rects.client.bottom)
        {
            client_rgn = NtGdiCreateRectRgn( rects.client.left, rects.client.top, rects.client.right, rects.client.bottom );
            NtGdiCombineRgn( client_rgn, client_rgn, whole_rgn, RGN_AND );

            /* check if update rgn contains complete nonclient area */
            if (type == SIMPLEREGION && EqualRect( &rects.window, &update ))
            {
                NtGdiDeleteObjectApp( whole_rgn );
                whole_rgn = (HRGN)1;
            }
        }
        else
        {
            client_rgn = whole_rgn;
            whole_rgn = 0;
        }

        if (whole_rgn) /* NOTE: WM_NCPAINT allows wParam to be 1 */
        {
            if (*flags & UPDATE_NONCLIENT)
            {
                /* Mark standard scroll bars as not painted before sending WM_NCPAINT */
                style = get_window_long( hwnd, GWL_STYLE );
                if (style & WS_HSCROLL)
                    set_standard_scroll_painted( hwnd, SB_HORZ, FALSE );
                if (style & WS_VSCROLL)
                    set_standard_scroll_painted( hwnd, SB_VERT, FALSE );

                send_message( hwnd, WM_NCPAINT, (WPARAM)whole_rgn, 0 );
            }
            if (whole_rgn > (HRGN)1) NtGdiDeleteObjectApp( whole_rgn );
        }
        set_thread_dpi_awareness_context( context );
    }
    return client_rgn;
}

/***********************************************************************
 *           send_erase
 *
 * Send a WM_ERASEBKGND message if needed, and optionally return the DC for painting.
 * If a DC is requested, the region is selected into it. In all cases the region is deleted.
 * Helper for erase_now and BeginPaint.
 */
static BOOL send_erase( HWND hwnd, UINT flags, HRGN client_rgn,
                        RECT *clip_rect, HDC *hdc_ret )
{
    BOOL need_erase = (flags & UPDATE_DELAYED_ERASE) != 0;
    HDC hdc = 0;
    RECT dummy;

    if (!clip_rect) clip_rect = &dummy;
    if (hdc_ret || (flags & UPDATE_ERASE))
    {
        UINT dcx_flags = DCX_INTERSECTRGN | DCX_USESTYLE;
        if (is_iconic(hwnd)) dcx_flags |= DCX_WINDOW;

        if ((hdc = NtUserGetDCEx( hwnd, client_rgn, dcx_flags )))
        {
            INT type = NtGdiGetAppClipBox( hdc, clip_rect );

            if (flags & UPDATE_ERASE)
            {
                /* don't erase if the clip box is empty */
                if (type != NULLREGION)
                    need_erase = !send_message( hwnd, WM_ERASEBKGND, (WPARAM)hdc, 0 );
            }
            if (!hdc_ret) release_dc( hwnd, hdc, TRUE );
        }

        if (hdc_ret) *hdc_ret = hdc;
    }
    if (!hdc) NtGdiDeleteObjectApp( client_rgn );
    return need_erase;
}

/***********************************************************************
 *           move_window_bits
 *
 * Move the window bits when a window is resized, or moved within a parent window.
 */
void move_window_bits( HWND hwnd, const struct window_rects *rects, const RECT *valid_rects )
{
    RECT dst = valid_rects[0], src = valid_rects[1];

    if (src.left - rects->visible.left != dst.left - rects->visible.left ||
        src.top - rects->visible.top != dst.top - rects->visible.top)
    {
        UINT flags = UPDATE_NOCHILDREN | UPDATE_CLIPCHILDREN;
        HRGN rgn = get_update_region( hwnd, &flags, NULL );
        HDC hdc = NtUserGetDCEx( hwnd, rgn, DCX_CACHE | DCX_WINDOW | DCX_EXCLUDERGN );

        TRACE( "copying %s -> %s\n", wine_dbgstr_rect( &src ), wine_dbgstr_rect( &dst ));
        OffsetRect( &src, -rects->window.left, -rects->window.top );
        OffsetRect( &dst, -rects->window.left, -rects->window.top );

        NtGdiStretchBlt( hdc, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top,
                         hdc, src.left, src.top, src.right - src.left, src.bottom - src.top, SRCCOPY, 0 );
        NtUserReleaseDC( hwnd, hdc );
    }
}


/***********************************************************************
 *           move_window_bits_surface
 *
 * Move the window bits from a previous window surface when its surface is recreated.
 */
void move_window_bits_surface( HWND hwnd, const RECT *window_rect, struct window_surface *old_surface,
                               const RECT *old_visible_rect, const RECT *valid_rects )
{
    char buffer[FIELD_OFFSET( BITMAPINFO, bmiColors[256] )];
    BITMAPINFO *info = (BITMAPINFO *)buffer;
    UINT flags = UPDATE_NOCHILDREN | UPDATE_CLIPCHILDREN;
    HRGN rgn = get_update_region( hwnd, &flags, NULL );
    HDC hdc = NtUserGetDCEx( hwnd, rgn, DCX_CACHE | DCX_WINDOW | DCX_EXCLUDERGN );
    void *bits;

    RECT dst = valid_rects[0];
    RECT src = valid_rects[1];

    TRACE( "copying %s -> %s\n", wine_dbgstr_rect( &src ), wine_dbgstr_rect( &dst ));
    OffsetRect( &src, -old_visible_rect->left, -old_visible_rect->top );
    OffsetRect( &dst, -window_rect->left, -window_rect->top );

    window_surface_lock( old_surface );
    bits = window_surface_get_color( old_surface, info );
    NtGdiSetDIBitsToDeviceInternal( hdc, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top,
                                    src.left - old_surface->rect.left, old_surface->rect.bottom - src.bottom,
                                    0, old_surface->rect.bottom - old_surface->rect.top,
                                    bits, info, DIB_RGB_COLORS, 0, 0, FALSE, NULL );
    window_surface_unlock( old_surface );
    NtUserReleaseDC( hwnd, hdc );
}


/* win4wine: whether the thread's caret is in a window (or it is for the server
 * to say), without a request to the server: few painted windows have it. */
static BOOL has_caret( HWND hwnd )
{
    struct object_lock lock = OBJECT_LOCK_INIT;
    const input_shm_t *input_shm;
    user_handle_t caret = 0;
    UINT status;

    if (!hwnd) return TRUE;
    while ((status = get_shared_input( GetCurrentThreadId(), &lock, &input_shm )) == STATUS_PENDING)
        caret = input_shm->caret;
    return status || LOWORD( caret ) == LOWORD( HandleToUlong( hwnd ));
}

/***********************************************************************
 *           NtUserBeginPaint (win32u.@)
 */
HDC WINAPI NtUserBeginPaint( HWND hwnd, PAINTSTRUCT *ps )
{
    HRGN hrgn;
    HDC hdc;
    BOOL erase;
    RECT rect;
    UINT flags = UPDATE_NONCLIENT | UPDATE_ERASE | UPDATE_PAINT | UPDATE_INTERNALPAINT | UPDATE_NOCHILDREN;

    if (win4wine_external_shell()) follow_pointer();
    if (has_caret( hwnd )) NtUserHideCaret( hwnd );

    if (!(hrgn = send_ncpaint( hwnd, NULL, &flags ))) return 0;

    erase = send_erase( hwnd, flags, hrgn, &rect, &hdc );

    TRACE( "hdc = %p box = (%s), fErase = %d\n", hdc, wine_dbgstr_rect(&rect), erase );

    if (!ps)
    {
        release_dc( hwnd, hdc, TRUE );
        return 0;
    }
    ps->fErase = erase;
    ps->rcPaint = rect;
    ps->hdc = hdc;
    return hdc;
}

/***********************************************************************
 *           NtUserEndPaint (win32u.@)
 */
BOOL WINAPI NtUserEndPaint( HWND hwnd, const PAINTSTRUCT *ps )
{
    if (has_caret( hwnd )) NtUserShowCaret( hwnd );
    flush_window_surfaces( FALSE );
    if (!ps) return FALSE;
    release_dc( hwnd, ps->hdc, TRUE );
    return TRUE;
}

/***********************************************************************
 *           erase_now
 *
 * Implementation of RDW_ERASENOW behavior.
 */
void erase_now( HWND hwnd, UINT rdw_flags )
{
    HWND child = 0;
    HRGN hrgn;
    BOOL need_erase = FALSE;

    if (is_window_hidden( hwnd )) return;

    /* loop while we find a child to repaint */
    for (;;)
    {
        UINT flags = UPDATE_NONCLIENT | UPDATE_ERASE;

        if (rdw_flags & RDW_NOCHILDREN) flags |= UPDATE_NOCHILDREN;
        else if (rdw_flags & RDW_ALLCHILDREN) flags |= UPDATE_ALLCHILDREN;
        if (need_erase) flags |= UPDATE_DELAYED_ERASE;
        else if (!has_window_to_erase( hwnd )) break;

        if (!(hrgn = send_ncpaint( hwnd, &child, &flags ))) break;
        need_erase = send_erase( child, flags, hrgn, NULL, NULL );

        if (!flags) break;  /* nothing more to do */
        if ((rdw_flags & RDW_NOCHILDREN) && !need_erase) break;
    }
}

/***********************************************************************
 *           update_now
 *
 * Implementation of RDW_UPDATENOW behavior.
 */
static void update_now( HWND hwnd, UINT rdw_flags )
{
    HWND child = 0;

    /* desktop window never gets WM_PAINT, only WM_ERASEBKGND */
    if (hwnd == get_desktop_window()) erase_now( hwnd, rdw_flags | RDW_NOCHILDREN );
    else if (is_window_hidden( hwnd )) return;

    /* loop while we find a child to repaint */
    for (;;)
    {
        UINT flags = UPDATE_PAINT | UPDATE_INTERNALPAINT;

        if (rdw_flags & RDW_NOCHILDREN) flags |= UPDATE_NOCHILDREN;
        else if (rdw_flags & RDW_ALLCHILDREN) flags |= UPDATE_ALLCHILDREN;

        if (!get_update_flags( hwnd, &child, &flags )) break;
        if (!flags) break;  /* nothing more to do */

        send_message( child, WM_PAINT, 0, 0 );
        if (rdw_flags & RDW_NOCHILDREN) break;
    }
}

/***********************************************************************
 *           NtUserRedrawWindow (win32u.@)
 */
BOOL WINAPI NtUserRedrawWindow( HWND hwnd, const RECT *rect, HRGN hrgn, UINT flags )
{
    static const RECT empty;
    BOOL ret;

    if (TRACE_ON(win))
    {
        if (hrgn)
        {
            RECT r;
            NtGdiGetRgnBox( hrgn, &r );
            TRACE( "%p region %p box %s ", hwnd, hrgn, wine_dbgstr_rect(&r) );
        }
        else if (rect)
            TRACE( "%p rect %s ", hwnd, wine_dbgstr_rect(rect) );
        else
            TRACE( "%p whole window ", hwnd );

        dump_rdw_flags(flags);
    }

    /* process pending expose events before painting */
    if (flags & RDW_UPDATENOW) check_for_events( QS_PAINT );

    if (rect && !hrgn)
    {
        RECT ordered = *rect;

        order_rect( &ordered );
        if (IsRectEmpty( &ordered )) ordered = empty;
        ret = redraw_window_rects( hwnd, flags, &ordered, 1 );
    }
    else if (!hrgn)
    {
        ret = redraw_window_rects( hwnd, flags, NULL, 0 );
    }
    else  /* need to build a list of the region rectangles */
    {
        DWORD size;
        RGNDATA *data;

        if (!(size = NtGdiGetRegionData( hrgn, 0, NULL ))) return FALSE;
        if (!(data = malloc( size ))) return FALSE;
        NtGdiGetRegionData( hrgn, size, data );
        if (!data->rdh.nCount)  /* empty region -> use a single all-zero rectangle */
            ret = redraw_window_rects( hwnd, flags, &empty, 1 );
        else
            ret = redraw_window_rects( hwnd, flags, (const RECT *)data->Buffer, data->rdh.nCount );
        free( data );
    }

    if (!hwnd) hwnd = get_desktop_window();

    if (flags & RDW_UPDATENOW) update_now( hwnd, flags );
    else if (flags & RDW_ERASENOW) erase_now( hwnd, flags );

    return ret;
}

/***********************************************************************
 *           NtUserValidateRect (win32u.@)
 */
BOOL WINAPI NtUserValidateRect( HWND hwnd, const RECT *rect )
{
    UINT flags = RDW_VALIDATE;

    if (!hwnd)
    {
        flags = RDW_ALLCHILDREN | RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ERASENOW;
        rect = NULL;
    }

    return NtUserRedrawWindow( hwnd, rect, 0, flags );
}

/***********************************************************************
 *           NtUserValidateRgn (win32u.@)
 */
BOOL WINAPI NtUserValidateRgn( HWND hwnd, HRGN hrgn )
{
    if (!hwnd)
    {
        RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
        return FALSE;
    }

    return NtUserRedrawWindow( hwnd, NULL, hrgn, RDW_VALIDATE );
}

/***********************************************************************
 *           NtUserGetUpdateRgn (win32u.@)
 */
INT WINAPI NtUserGetUpdateRgn( HWND hwnd, HRGN hrgn, BOOL erase )
{
    INT retval = ERROR;
    UINT flags = UPDATE_NOCHILDREN, context;
    HRGN update_rgn;

    context = set_thread_dpi_awareness_context( get_window_dpi_awareness_context( hwnd ));

    if (erase) flags |= UPDATE_NONCLIENT | UPDATE_ERASE;

    if ((update_rgn = send_ncpaint( hwnd, NULL, &flags )))
    {
        retval = NtGdiCombineRgn( hrgn, update_rgn, 0, RGN_COPY );
        if (send_erase( hwnd, flags, update_rgn, NULL, NULL ))
        {
            flags = UPDATE_DELAYED_ERASE;
            get_update_flags( hwnd, NULL, &flags );
        }
        /* map region to client coordinates */
        map_window_region( 0, hwnd, hrgn );
    }
    set_thread_dpi_awareness_context( context );
    return retval;
}

/***********************************************************************
 *           NtUserGetUpdateRect (win32u.@)
 */
BOOL WINAPI NtUserGetUpdateRect( HWND hwnd, RECT *rect, BOOL erase )
{
    UINT flags = UPDATE_NOCHILDREN;
    HRGN update_rgn;
    BOOL need_erase;

    if (erase) flags |= UPDATE_NONCLIENT | UPDATE_ERASE;

    if (!(update_rgn = send_ncpaint( hwnd, NULL, &flags ))) return FALSE;

    if (rect && NtGdiGetRgnBox( update_rgn, rect ) != NULLREGION)
    {
        HDC hdc = NtUserGetDCEx( hwnd, 0, DCX_USESTYLE );
        DWORD layout = NtGdiSetLayout( hdc, -1, 0 );  /* map_window_points mirrors already */
        UINT win_dpi = get_dpi_for_window( hwnd );
        map_window_points( 0, hwnd, (POINT *)rect, 2, win_dpi );
        *rect = map_dpi_rect( *rect, win_dpi, get_thread_dpi() );
        NtGdiTransformPoints( hdc, (POINT *)rect, (POINT *)rect, 2, NtGdiDPtoLP );
        NtGdiSetLayout( hdc, -1, layout );
        NtUserReleaseDC( hwnd, hdc );
    }
    need_erase = send_erase( hwnd, flags, update_rgn, NULL, NULL );

    /* check if we still have an update region */
    flags = UPDATE_PAINT | UPDATE_NOCHILDREN;
    if (need_erase) flags |= UPDATE_DELAYED_ERASE;
    return get_update_flags( hwnd, NULL, &flags ) && (flags & UPDATE_PAINT);
}

/***********************************************************************
 *           NtUserExcludeUpdateRgn (win32u.@)
 */
INT WINAPI NtUserExcludeUpdateRgn( HDC hdc, HWND hwnd )
{
    HRGN update_rgn = NtGdiCreateRectRgn( 0, 0, 0, 0 );
    INT ret = NtUserGetUpdateRgn( hwnd, update_rgn, FALSE );

    if (ret != ERROR)
    {
        UINT context;
        POINT pt;

        context = set_thread_dpi_awareness_context( get_window_dpi_awareness_context( hwnd ));
        NtGdiGetDCPoint( hdc, NtGdiGetDCOrg, &pt );
        map_window_points( 0, hwnd, &pt, 1, get_thread_dpi() );
        NtGdiOffsetRgn( update_rgn, -pt.x, -pt.y );
        ret = NtGdiExtSelectClipRgn( hdc, update_rgn, RGN_DIFF );
        set_thread_dpi_awareness_context( context );
    }
    NtGdiDeleteObjectApp( update_rgn );
    return ret;
}

/***********************************************************************
 *           NtUserInvalidateRgn (win32u.@)
 */
BOOL WINAPI NtUserInvalidateRgn( HWND hwnd, HRGN hrgn, BOOL erase )
{
    if (!hwnd)
    {
        RtlSetLastWin32Error( ERROR_INVALID_WINDOW_HANDLE );
        return FALSE;
    }

    return NtUserRedrawWindow( hwnd, NULL, hrgn, RDW_INVALIDATE | (erase ? RDW_ERASE : 0) );
}

/***********************************************************************
 *           NtUserInvalidateRect (win32u.@)
 */
BOOL WINAPI NtUserInvalidateRect( HWND hwnd, const RECT *rect, BOOL erase )
{
    UINT flags = RDW_INVALIDATE | (erase ? RDW_ERASE : 0);

    if (!hwnd)
    {
        flags = RDW_ALLCHILDREN | RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ERASENOW;
        rect = NULL;
    }

    return NtUserRedrawWindow( hwnd, rect, 0, flags );
}

/***********************************************************************
 *           NtUserLockWindowUpdate (win32u.@)
 */
BOOL WINAPI NtUserLockWindowUpdate( HWND hwnd )
{
    static HWND locked_hwnd;

    FIXME( "(%p), partial stub!\n", hwnd );

    if (!hwnd)
    {
        locked_hwnd = NULL;
        return TRUE;
    }
    return !InterlockedCompareExchangePointer( (void **)&locked_hwnd, hwnd, 0 );
}

/*************************************************************************
 *             fix_caret
 *
 * Helper for NtUserScrollWindowEx:
 * If the return value is 0, no special caret handling is necessary.
 * Otherwise the return value is the handle of the window that owns the
 * caret. Its caret needs to be hidden during the scroll operation and
 * moved to new_caret_pos if move_caret is TRUE.
 */
static HWND fix_caret( HWND hwnd, const RECT *scroll_rect, INT dx, INT dy,
                       UINT flags, BOOL *move_caret, POINT *new_caret_pos )
{
    RECT rect, mapped_caret;
    GUITHREADINFO info;

    info.cbSize = sizeof(info);
    if (!NtUserGetGUIThreadInfo( GetCurrentThreadId(), &info )) return 0;
    if (!info.hwndCaret) return 0;

    mapped_caret = info.rcCaret;
    if (info.hwndCaret == hwnd)
    {
        /* The caret needs to be moved along with scrolling even if it's
         * outside the visible area. Otherwise, when the caret is scrolled
         * out from the view, the position won't get updated anymore and
         * the caret will never scroll back again. */
        *move_caret = TRUE;
        new_caret_pos->x = info.rcCaret.left + dx;
        new_caret_pos->y = info.rcCaret.top + dy;
    }
    else
    {
        *move_caret = FALSE;
        if (!(flags & SW_SCROLLCHILDREN) || !is_child( hwnd, info.hwndCaret ))
            return 0;
        map_window_points( info.hwndCaret, hwnd, (POINT *)&mapped_caret, 2, get_thread_dpi() );
    }

    /* If the caret is not in the src/dest rects, all is fine done. */
    if (!intersect_rect( &rect, scroll_rect, &mapped_caret ))
    {
        rect = *scroll_rect;
        OffsetRect( &rect, dx, dy );
        if (!intersect_rect( &rect, &rect, &mapped_caret ))
            return 0;
    }

    /* Indicate that the caret needs to be updated during the scrolling. */
    return info.hwndCaret;
}

/*************************************************************************
 *           NtUserScrollWindowEx (win32u.@)
 *
 * Note: contrary to what the doc says, pixels that are scrolled from the
 *      outside of clipRect to the inside are NOT painted.
 */
INT WINAPI NtUserScrollWindowEx( HWND hwnd, INT dx, INT dy, const RECT *rect,
                                 const RECT *clip_rect, HRGN update_rgn,
                                 RECT *update_rect, UINT flags )
{
    BOOL update = update_rect || update_rgn || flags & (SW_INVALIDATE | SW_ERASE);
    BOOL own_rgn = TRUE, move_caret = FALSE;
    HRGN temp_rgn, winupd_rgn = 0;
    INT retval = NULLREGION;
    HWND caret_hwnd = NULL;
    POINT new_caret_pos;
    RECT rc, cliprc;
    int rdw_flags;
    HDC hdc;

    TRACE( "%p, %d,%d update_rgn=%p update_rect = %p %s %04x\n",
           hwnd, dx, dy, update_rgn, update_rect, wine_dbgstr_rect(rect), flags );
    TRACE( "clip_rect = %s\n", wine_dbgstr_rect(clip_rect) );
    if (flags & ~(SW_SCROLLCHILDREN | SW_INVALIDATE | SW_ERASE | SW_NODCCACHE))
        FIXME( "some flags (%04x) are unhandled\n", flags );

    rdw_flags = (flags & SW_ERASE) && (flags & SW_INVALIDATE) ?
        RDW_INVALIDATE | RDW_ERASE  : RDW_INVALIDATE;

    hwnd = get_full_window_handle( hwnd );

    if (!is_window_drawable( hwnd, TRUE ))
        SetRectEmpty( &rc );
    else
        get_client_rect( hwnd, &rc, get_thread_dpi() );

    if (clip_rect) intersect_rect( &cliprc, &rc, clip_rect );
    else cliprc = rc;

    if (rect) intersect_rect( &rc, &rc, rect );
    if (update_rgn) own_rgn = FALSE;
    else if (update) update_rgn = NtGdiCreateRectRgn( 0, 0, 0, 0 );

    new_caret_pos.x = new_caret_pos.y = 0;

    if (!IsRectEmpty( &cliprc ) && (dx || dy))
    {
        DWORD style = get_window_long( hwnd, GWL_STYLE );
        DWORD dcxflags = 0;

        caret_hwnd = fix_caret( hwnd, &rc, dx, dy, flags, &move_caret, &new_caret_pos );
        if (caret_hwnd) NtUserHideCaret( caret_hwnd );

        if (!(flags & SW_NODCCACHE)) dcxflags |= DCX_CACHE;
        if (style & WS_CLIPSIBLINGS) dcxflags |= DCX_CLIPSIBLINGS;
        if (get_class_long( hwnd, GCL_STYLE, FALSE ) & CS_PARENTDC) dcxflags |= DCX_PARENTCLIP;
        if (!(flags & SW_SCROLLCHILDREN) && (style & WS_CLIPCHILDREN))
            dcxflags |= DCX_CLIPCHILDREN;
        hdc = NtUserGetDCEx( hwnd, 0, dcxflags);
        if (hdc)
        {
            NtUserScrollDC( hdc, dx, dy, &rc, &cliprc, update_rgn, update_rect );
            NtUserReleaseDC( hwnd, hdc );
            if (!update) NtUserRedrawWindow( hwnd, NULL, update_rgn, rdw_flags );
        }

        /* If the windows has an update region, this must be scrolled as well.
         * Keep a copy in winupd_rgn to be added to hrngUpdate at the end. */
        temp_rgn = NtGdiCreateRectRgn( 0, 0, 0, 0 );
        retval = NtUserGetUpdateRgn( hwnd, temp_rgn, FALSE );
        if (retval != NULLREGION)
        {
            HRGN clip_rgn = NtGdiCreateRectRgn( cliprc.left, cliprc.top,
                                                cliprc.right, cliprc.bottom );
            if (!own_rgn)
            {
                winupd_rgn = NtGdiCreateRectRgn( 0, 0, 0, 0);
                NtGdiCombineRgn( winupd_rgn, temp_rgn, 0, RGN_COPY);
            }
            NtGdiOffsetRgn( temp_rgn, dx, dy );
            NtGdiCombineRgn( temp_rgn, temp_rgn, clip_rgn, RGN_AND );
            if (!own_rgn) NtGdiCombineRgn( winupd_rgn, winupd_rgn, temp_rgn, RGN_OR );
            NtUserRedrawWindow( hwnd, NULL, temp_rgn, rdw_flags );

           /*
            * Catch the case where the scrolling amount exceeds the size of the
            * original window. This generated a second update area that is the
            * location where the original scrolled content would end up.
            * This second region is not returned by the ScrollDC and sets
            * ScrollWindowEx apart from just a ScrollDC.
            *
            * This has been verified with testing on windows.
            */
            if (abs( dx ) > abs( rc.right - rc.left ) || abs( dy ) > abs( rc.bottom - rc.top ))
            {
                NtGdiSetRectRgn( temp_rgn, rc.left + dx, rc.top + dy, rc.right+dx, rc.bottom + dy );
                NtGdiCombineRgn( temp_rgn, temp_rgn, clip_rgn, RGN_AND );
                NtGdiCombineRgn( update_rgn, update_rgn, temp_rgn, RGN_OR );

                if (update_rect)
                {
                    RECT temp_rect;
                    NtGdiGetRgnBox( temp_rgn, &temp_rect );
                    union_rect( update_rect, update_rect, &temp_rect );
                }

                if (!own_rgn) NtGdiCombineRgn( winupd_rgn, winupd_rgn, temp_rgn, RGN_OR );
            }
            NtGdiDeleteObjectApp( clip_rgn );
        }
        NtGdiDeleteObjectApp( temp_rgn );
    }
    else
    {
        /* nothing was scrolled */
        if (!own_rgn) NtGdiSetRectRgn( update_rgn, 0, 0, 0, 0 );
        SetRectEmpty( update_rect );
    }

    if (flags & SW_SCROLLCHILDREN)
    {
        HWND *list = list_window_children( hwnd );
        if (list)
        {
            RECT r, dummy;
            int i;

            for (i = 0; list[i]; i++)
            {
                get_window_rect_rel( list[i], COORDS_PARENT, &r, get_thread_dpi() );
                if (!rect || intersect_rect( &dummy, &r, rect ))
                    NtUserSetWindowPos( list[i], 0, r.left + dx, r.top  + dy, 0, 0,
                                        SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE |
                                        SWP_NOREDRAW | SWP_DEFERERASE );
            }
            free( list );
        }
    }

    if (flags & (SW_INVALIDATE | SW_ERASE))
        NtUserRedrawWindow( hwnd, NULL, update_rgn, rdw_flags |
                            ((flags & SW_SCROLLCHILDREN) ? RDW_ALLCHILDREN : 0 ) );

    if (winupd_rgn)
    {
        NtGdiCombineRgn( update_rgn, update_rgn, winupd_rgn, RGN_OR );
        NtGdiDeleteObjectApp( winupd_rgn );
    }

    if (move_caret) NtUserSetCaretPos( new_caret_pos.x, new_caret_pos.y );
    if (caret_hwnd) NtUserShowCaret( caret_hwnd );
    if (own_rgn && update_rgn) NtGdiDeleteObjectApp( update_rgn );

    return retval;
}

/************************************************************************
 *           NtUserPrintWindow (win32u.@)
 */
BOOL WINAPI NtUserPrintWindow( HWND hwnd, HDC hdc, UINT flags )
{
    RECT rect = {0};
    HDC hwnd_dc;

    TRACE( "hwnd %p, hdc %p, flags %#x\n", hwnd, hdc, flags );

    if (flags & PW_RENDERFULLCONTENT)
        WARN( "PW_RENDERFULLCONTENT is unsupported.\n" );

    if (!is_window( hwnd ) || flags & ~(PW_CLIENTONLY | PW_RENDERFULLCONTENT))
        return FALSE;

    if (flags & PW_CLIENTONLY)
        NtUserGetClientRect( hwnd, &rect, NtUserGetDpiForWindow( hwnd ) );
    else
        NtUserGetWindowRect( hwnd, &rect, NtUserGetDpiForWindow( hwnd ) );

    if (is_window_visible( hwnd ))
    {
        NtUserRedrawWindow( hwnd, NULL, NULL, RDW_INVALIDATE | RDW_FRAME | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW );
        hwnd_dc = flags & PW_CLIENTONLY ? NtUserGetDC( hwnd ) : NtUserGetWindowDC( hwnd );
        NtGdiBitBlt( hdc, 0, 0, rect.right - rect.left, rect.bottom - rect.top, hwnd_dc, 0, 0, SRCCOPY, 0, 0 );
        NtUserReleaseDC( hwnd, hwnd_dc );
    }
    else
    {
        NtGdiPatBlt( hdc, 0, 0, rect.right - rect.left, rect.bottom - rect.top, BLACKNESS );
    }

    return TRUE;
}
