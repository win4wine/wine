/*
 * Changes that wineserver counts in the user shared data page (win4wine)
 *
 * The external shells ask for the same missing registry keys and tell the
 * same window events hundreds of times while a folder window opens. What the
 * server writes here (behind the end of KUSER_SHARED_DATA, which every process
 * has mapped) says that the answer is still the same, without asking.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef __WINE_WINE_SHARED_CHANGES_H
#define __WINE_WINE_SHARED_CHANGES_H

struct shared_changes
{
    LONG registry_keys;   /* counts registry keys that appeared, disappeared or changed their name */
    LONG winevents[2];    /* events some WinEvent hook was ever set for: see winevent_bit */
    LONG child_winevents[2];  /* the same, without the hooks with WINEVENT_TOPLEVEL_ONLY */
    LONG registry_values; /* counts registry values that were set or deleted */
    LONG foreign_tokens;  /* counts tokens that a thread got from another one */
};

#define SHARED_CHANGES_OFFSET 0xf00

/* An information class of the server's enum_key_value: as many values from the
 * index on as fit. The reply's type is their number, total that of the key. */
#define KEY_VALUE_LIST_INFORMATION 0x57340001

struct key_value_list_entry
{
    unsigned int type;
    unsigned int namelen;  /* in bytes */
    unsigned int datalen;
    /* the name, the data, padding to 4 bytes */
};

static inline unsigned int key_value_list_entry_size( unsigned int namelen, unsigned int datalen )
{
    return (sizeof(struct key_value_list_entry) + namelen + datalen + 3) & ~3;
}

/* A flag for SetWinEventHook: only for events of children of the desktop
 * window. The bridge (win4wine's proxy.exe) follows the tasks, and was told
 * of every control of every window. */
#define WINEVENT_TOPLEVEL_ONLY 0x1000

C_ASSERT( sizeof(KUSER_SHARED_DATA) <= SHARED_CHANGES_OFFSET );

static inline volatile struct shared_changes *get_shared_changes( const void *user_shared_data )
{
    return (volatile struct shared_changes *)((char *)user_shared_data + SHARED_CHANGES_OFFSET);
}

/* The bit of an event: the system events 0-0x1f, the object events 0x8000-0x801f;
 * -1 for the others. */
static inline int winevent_bit( unsigned int event )
{
    if (event < 0x20) return event;
    if (event >= 0x8000 && event < 0x8020) return event - 0x8000 + 32;
    return -1;
}

#endif /* __WINE_WINE_SHARED_CHANGES_H */
