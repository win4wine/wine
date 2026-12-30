/*
 * Names of a visual style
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

#ifndef __WINE_UXTHEME_NAMES_H
#define __WINE_UXTHEME_NAMES_H

#include "windef.h"
#include "winbase.h"
#include "winnls.h"

/* Whether two names are the same but for their case, as CompareStringW with NORM_IGNORECASE
 * says; -1 is the length up to the 0. Reading a theme compares names some 10000 times, nearly
 * all of ASCII letters, where the locale does not matter. */
static inline BOOL theme_names_equal_n(LPCWSTR a, int len_a, LPCWSTR b, int len_b)
{
    int i;

    if (!a || !b) return a == b;
    for (i = 0;; i++)
    {
        WCHAR ca = i == len_a ? 0 : a[i], cb = i == len_b ? 0 : b[i];

        if ((!ca && i != len_a && len_a >= 0) || (!cb && i != len_b && len_b >= 0)) break;
        if (!ca && !cb) return TRUE;
        if ((ca && (ca < ' ' || ca > '~')) || (cb && (cb < ' ' || cb > '~'))) break;
        if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if (ca != cb) return FALSE;
    }
    return CompareStringW(LOCALE_SYSTEM_DEFAULT, NORM_IGNORECASE, a, len_a, b, len_b) == CSTR_EQUAL;
}

static inline BOOL theme_names_equal(LPCWSTR a, LPCWSTR b)
{
    return theme_names_equal_n(a, -1, b, -1);
}

#endif
