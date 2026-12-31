/*
 * win4wine: devices written to the registry with Windows' own INF files
 * (inputdevs.c, sysdevs.c)
 *
 * Copyright 2026, 2027 win4wine contributors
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

#ifndef __SETUPAPI_DEVINF_H
#define __SETUPAPI_DEVINF_H

#define ENUM_KEY  L"System\\CurrentControlSet\\Enum"
#define CLASS_KEY L"System\\CurrentControlSet\\Control\\Class"
/* the mark of the device keys that sysdevs.c writes */
#define SYSTEM_DEVICE_MARK L"Win4WineDevice"

struct driver_match
{
    WCHAR description[256];
    WCHAR manufacturer[256];
    WCHAR section[128];
    WCHAR id[128];
    int   rank;
};

extern HINF open_inf( const WCHAR *name, WCHAR *path, DWORD size );
extern BOOL match_driver( HINF hinf, const WCHAR *inf, const WCHAR *ids, struct driver_match *best );
extern BOOL decorated( HINF hinf, const WCHAR *base, WCHAR *name, DWORD size );
extern BOOL addreg_value( HINF hinf, const WCHAR *inf, const WCHAR *install, const WCHAR *name,
                          WCHAR *value, DWORD size );
extern void localize( HINF hinf, const WCHAR *inf, WCHAR *text, DWORD size );
extern void write_driver_version( HINF hinf, HKEY key );
extern BOOL driver_key( HKEY device, const WCHAR *guid, WCHAR *driver, DWORD size );
extern void set_string( HKEY key, const WCHAR *name, const WCHAR *value );
extern void set_dword( HKEY key, const WCHAR *name, DWORD value );

#endif /* __SETUPAPI_DEVINF_H */
