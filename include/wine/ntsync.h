/*
 * Interface of the Linux ntsync driver (/dev/ntsync)
 *
 * The same as <linux/ntsync.h> since Linux 6.14. The header is not taken from
 * the system: distributions with an older kernel (Debian 13) ship one with a
 * part of the interface only, and Wine built there would do without ntsync on
 * every machine. Whether the driver is there is found out at run time.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WINE_WINE_NTSYNC_H
#define __WINE_WINE_NTSYNC_H

#include <stdint.h>
#include <sys/ioctl.h>

struct ntsync_sem_args
{
    uint32_t count;
    uint32_t max;
};

struct ntsync_mutex_args
{
    uint32_t owner;
    uint32_t count;
};

struct ntsync_event_args
{
    uint32_t manual;
    uint32_t signaled;
};

struct ntsync_wait_args
{
    uint64_t timeout;
    uint64_t objs;
    uint32_t count;
    uint32_t index;
    uint32_t flags;
    uint32_t owner;
    uint32_t alert;
    uint32_t pad;
};

#define NTSYNC_WAIT_REALTIME    0x1
#define NTSYNC_MAX_WAIT_COUNT   64

#define NTSYNC_IOC_CREATE_SEM   _IOW ( 'N', 0x80, struct ntsync_sem_args )
#define NTSYNC_IOC_SEM_RELEASE  _IOWR( 'N', 0x81, uint32_t )
#define NTSYNC_IOC_WAIT_ANY     _IOWR( 'N', 0x82, struct ntsync_wait_args )
#define NTSYNC_IOC_WAIT_ALL     _IOWR( 'N', 0x83, struct ntsync_wait_args )
#define NTSYNC_IOC_CREATE_MUTEX _IOW ( 'N', 0x84, struct ntsync_mutex_args )
#define NTSYNC_IOC_MUTEX_UNLOCK _IOWR( 'N', 0x85, struct ntsync_mutex_args )
#define NTSYNC_IOC_MUTEX_KILL   _IOW ( 'N', 0x86, uint32_t )
#define NTSYNC_IOC_CREATE_EVENT _IOW ( 'N', 0x87, struct ntsync_event_args )
#define NTSYNC_IOC_EVENT_SET    _IOR ( 'N', 0x88, uint32_t )
#define NTSYNC_IOC_EVENT_RESET  _IOR ( 'N', 0x89, uint32_t )
#define NTSYNC_IOC_EVENT_PULSE  _IOR ( 'N', 0x8a, uint32_t )
#define NTSYNC_IOC_SEM_READ     _IOR ( 'N', 0x8b, struct ntsync_sem_args )
#define NTSYNC_IOC_MUTEX_READ   _IOR ( 'N', 0x8c, struct ntsync_mutex_args )
#define NTSYNC_IOC_EVENT_READ   _IOR ( 'N', 0x8d, struct ntsync_event_args )

#endif /* __WINE_WINE_NTSYNC_H */
