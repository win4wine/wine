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

#if 0
#pragma makedep unix
#endif

#include "config.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <net/if.h>
#ifdef HAVE_LINUX_WIRELESS_H
# include <linux/wireless.h>
#endif

#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winternl.h"

#include "unixlib.h"

#ifdef HAVE_LINUX_WIRELESS_H

/* Windows' percent of a signal: 0 at -100 dBm, 100 at -50 dBm */
static UINT rssi_quality( int rssi )
{
    if (rssi <= -100) return 0;
    if (rssi >= -50) return 100;
    return 2 * (rssi + 100);
}

static UINT frequency_channel( const struct iw_freq *freq )
{
    double mhz = freq->m;
    int i;

    if (!freq->e && freq->m < 1000) return freq->m; /* the channel itself */
    for (i = 0; i < freq->e; i++) mhz *= 10;
    mhz /= 1000000;
    if (mhz > 2483 && mhz < 2485) return 14;
    if (mhz > 2400 && mhz < 2484) return (mhz - 2407) / 5;
    if (mhz > 5950) return (mhz - 5950) / 5;
    if (mhz > 5000) return (mhz - 5000) / 5;
    return 0;
}

static NTSTATUS get_link( void *args )
{
    static const BYTE no_ap[6];
    struct get_link_params *params = args;
    struct iw_statistics stats;
    char name[IF_NAMESIZE];
    struct iwreq req;
    int fd;

    params->connected = params->ssid_len = params->quality = params->rate = params->channel = 0;
    params->rssi = 0;
    memset( params->ssid, 0, sizeof(params->ssid) );
    memset( params->bssid, 0, sizeof(params->bssid) );
    if (!if_indextoname( params->index, name )) return STATUS_NOT_FOUND;
    if ((fd = socket( AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0 )) == -1) return STATUS_NO_MORE_FILES;

    memset( &req, 0, sizeof(req) );
    strcpy( req.ifr_name, name );
    if (ioctl( fd, SIOCGIWAP, &req ) == -1 || !memcmp( req.u.ap_addr.sa_data, no_ap, 6 )) goto done;
    memcpy( params->bssid, req.u.ap_addr.sa_data, 6 );

    memset( &req.u, 0, sizeof(req.u) );
    req.u.essid.pointer = params->ssid;
    req.u.essid.length = sizeof(params->ssid);
    if (ioctl( fd, SIOCGIWESSID, &req ) == -1) goto done;
    params->ssid_len = min( req.u.essid.length, sizeof(params->ssid) );
    params->connected = 1;

    memset( &req.u, 0, sizeof(req.u) );
    memset( &stats, 0, sizeof(stats) );
    req.u.data.pointer = &stats;
    req.u.data.length = sizeof(stats);
    req.u.data.flags = 1; /* clear the updated flags */
    if (ioctl( fd, SIOCGIWSTATS, &req ) != -1)
    {
        if ((stats.qual.updated & IW_QUAL_DBM) && !(stats.qual.updated & IW_QUAL_LEVEL_INVALID))
        {
            params->rssi = (int)stats.qual.level - 0x100;
            params->quality = rssi_quality( params->rssi );
        }
        else if (!(stats.qual.updated & IW_QUAL_QUAL_INVALID)) /* cfg80211's is out of 70 */
            params->quality = min( stats.qual.qual * 100 / 70, 100 );
    }

    memset( &req.u, 0, sizeof(req.u) );
    if (ioctl( fd, SIOCGIWRATE, &req ) != -1 && req.u.bitrate.value > 0) params->rate = req.u.bitrate.value / 1000;
    memset( &req.u, 0, sizeof(req.u) );
    if (ioctl( fd, SIOCGIWFREQ, &req ) != -1) params->channel = frequency_channel( &req.u.freq );

done:
    close( fd );
    return STATUS_SUCCESS;
}

#else

static NTSTATUS get_link( void *args )
{
    return STATUS_NOT_SUPPORTED;
}

#endif

static NTSTATUS write_key( void *args )
{
    struct write_key_params *params = args;
    const char *dir = getenv( "XDG_RUNTIME_DIR" );
    size_t len = strlen( params->key );
    BOOL written;
    int fd;

    if (!dir || snprintf( params->path, sizeof(params->path), "%s/wlanapi-key-XXXXXX", dir ) >= sizeof(params->path))
        return STATUS_OBJECT_PATH_NOT_FOUND;
    if ((fd = mkstemp( params->path )) == -1) return STATUS_ACCESS_DENIED; /* made with mode 0600 */
    written = write( fd, params->key, len ) == len;
    close( fd );
    if (written) return STATUS_SUCCESS;
    unlink( params->path );
    return STATUS_DISK_FULL;
}

const unixlib_entry_t __wine_unix_call_funcs[] =
{
    get_link,
    write_key,
};

#ifdef _WIN64

const unixlib_entry_t __wine_unix_call_wow64_funcs[] =
{
    get_link,
    write_key,
};

#endif
