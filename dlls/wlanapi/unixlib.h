/*
 * The state of a wireless interface (win4wine)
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

#include "wine/unixlib.h"

/* no pointers: the same for 32-bit programs */
struct get_link_params
{
    UINT index;       /* in: the interface's index */
    UINT connected;   /* the rest is 0 without a network */
    UINT ssid_len;
    BYTE ssid[32];
    BYTE bssid[8];
    INT  rssi;        /* dBm, 0 when the driver does not tell it */
    UINT quality;     /* percent */
    UINT rate;        /* kbit/s */
    UINT channel;
};

/* a key in a new file that only the user can read, for the settings helper */
struct write_key_params
{
    char key[80];
    char path[256];   /* out: the file */
};

enum unix_funcs
{
    unix_get_link,
    unix_write_key,
};
