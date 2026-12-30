/*
 * Registry functions
 *
 * Copyright 1999 Juergen Schmied
 * Copyright 2000 Alexandre Julliard
 * Copyright 2005 Ivan Leo Puoti, Laurent Pinchart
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
 *
 */

#if 0
#pragma makedep unix
#endif

#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>

#include "ntstatus.h"
#include "winternl.h"
#include "ddk/wdm.h"
#include "unix_private.h"
#include "wine/debug.h"
#include "wine/shared_changes.h"
#include "wine/win4wine.h"

WINE_DEFAULT_DEBUG_CHANNEL(reg);

/* maximum length of a value name in bytes (without terminating null) */
#define MAX_VALUE_LENGTH (16383 * sizeof(WCHAR))


NTSTATUS open_hkcu_key( const char *path, HANDLE *key )
{
    NTSTATUS status;
    char buffer[256];
    WCHAR bufferW[256];
    DWORD_PTR sid_data[(sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE) / sizeof(DWORD_PTR)];
    DWORD i, len = sizeof(sid_data);
    SID *sid;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES attr;

    status = NtQueryInformationToken( GetCurrentThreadEffectiveToken(), TokenUser, sid_data, len, &len );
    if (status) return status;

    sid = ((TOKEN_USER *)sid_data)->User.Sid;
    len = snprintf( buffer, sizeof(buffer), "\\Registry\\User\\S-%u-%u", sid->Revision,
                   MAKELONG( MAKEWORD( sid->IdentifierAuthority.Value[5], sid->IdentifierAuthority.Value[4] ),
                             MAKEWORD( sid->IdentifierAuthority.Value[3], sid->IdentifierAuthority.Value[2] )));
    for (i = 0; i < sid->SubAuthorityCount; i++)
        len += snprintf( buffer + len, sizeof(buffer) - len, "-%u", sid->SubAuthority[i] );
    len += snprintf( buffer + len, sizeof(buffer) - len, "\\%s", path );

    ascii_to_unicode( bufferW, buffer, len + 1 );
    init_unicode_string( &name, bufferW );
    InitializeObjectAttributes( &attr, &name, OBJ_CASE_INSENSITIVE, 0, NULL );
    return NtCreateKey( key, KEY_ALL_ACCESS, &attr, 0, NULL, 0, NULL );
}


static void add_read_handle( HANDLE handle );

/******************************************************************************
 *              NtCreateKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtCreateKey( HANDLE *key, ACCESS_MASK access, const OBJECT_ATTRIBUTES *attr,
                             ULONG index, const UNICODE_STRING *class, ULONG options, ULONG *dispos )
{
    unsigned int ret;
    data_size_t len;
    struct object_attributes *objattr;

    *key = 0;
    if (attr->Length != sizeof(OBJECT_ATTRIBUTES)) return STATUS_INVALID_PARAMETER;
    if (!attr->ObjectName->Length && !attr->RootDirectory) return STATUS_OBJECT_PATH_SYNTAX_BAD;
    if ((ret = wine_server_alloc_object_attributes( attr, &objattr, &len ))) return ret;
    objattr->attributes |= OBJ_OPENIF | OBJ_CASE_INSENSITIVE;

    TRACE( "(%p,%s,%s,%x,%x,%p)\n", attr->RootDirectory, debugstr_us(attr->ObjectName),
           debugstr_us(class), options, access, key );

    SERVER_START_REQ( create_key )
    {
        req->access     = access;
        req->options    = options;
        wine_server_add_data( req, objattr, len );
        if (class) wine_server_add_data( req, class->Buffer, class->Length );
        ret = wine_server_call( req );
        *key = wine_server_ptr_handle( reply->hkey );
    }
    SERVER_END_REQ;

    if (ret == STATUS_OBJECT_NAME_EXISTS)
    {
        if (dispos) *dispos = REG_OPENED_EXISTING_KEY;
        ret = STATUS_SUCCESS;
    }
    else if (ret == STATUS_SUCCESS)
    {
        if (dispos) *dispos = REG_CREATED_NEW_KEY;
    }
    if (!ret) add_read_handle( *key );

    TRACE( "<- %p\n", *key );
    free( objattr );
    return ret;
}


/******************************************************************************
 *              NtCreateKeyTransacted  (NTDLL.@)
 */
NTSTATUS WINAPI NtCreateKeyTransacted( HANDLE *key, ACCESS_MASK access, const OBJECT_ATTRIBUTES *attr,
                                       ULONG index, const UNICODE_STRING *class, ULONG options,
                                       HANDLE transacted, ULONG *dispos )
{
    FIXME( "(%p,%s,%s,%x,%x,%p,%p)\n", attr->RootDirectory, debugstr_us(attr->ObjectName),
           debugstr_us(class), options, access, transacted, key );
    return STATUS_NOT_IMPLEMENTED;
}


/* Keys that were not there (win4wine)
 *
 * XP's Explorer opens the same few hundred keys that do not exist over and
 * over (policies, shell extensions of each folder): more than half of the keys
 * it asks for while a folder window opens. In the external shells they are
 * remembered until wineserver reports that some key appeared, disappeared or
 * got another name, or the root's handle is closed. */

#define MISSING_KEYS     1024
#define MISSING_KEY_NAME 124
#define MISSING_KEY_ROOTS 4096

struct missing_key
{
    HANDLE       root;
    unsigned int root_use;    /* missing_key_roots of the root's handle */
    LONG         changes;     /* the server's count of changes before the key was asked for */
    ACCESS_MASK  access;
    ULONG        attributes;
    ULONG        len;         /* of the name in bytes, 0 for a free entry */
    WCHAR        name[MISSING_KEY_NAME];
};

static struct missing_key missing_keys[MISSING_KEYS];
static unsigned int missing_key_roots[MISSING_KEY_ROOTS];  /* counts a handle's closes */
/* Only ever tried: a thread may be suspended while it holds it. */
static pthread_mutex_t missing_keys_mutex = PTHREAD_MUTEX_INITIALIZER;

/* handle is about to be closed, and may stand for another key afterwards */
void missing_keys_forget_root( HANDLE handle )
{
    UINT_PTR index = (UINT_PTR)handle >> 2;

    if (index < MISSING_KEY_ROOTS) __atomic_add_fetch( &missing_key_roots[index], 1, __ATOMIC_SEQ_CST );
}

/* What a thread with another token may open differs from what the others may:
 * it neither uses nor adds to what is remembered of keys. */
static LONG other_impersonated;  /* one that is not the calling thread got a token */

void set_impersonating( HANDLE thread, BOOL impersonating )
{
    if (thread == GetCurrentThread()) get_thread_data()->impersonating = impersonating;
    else if (impersonating) WriteNoFence( &other_impersonated, TRUE );
}

/* whether the calling thread surely has no token of its own */
BOOL is_not_impersonating(void)
{
    return win4wine_external_shell() && !get_thread_data()->impersonating &&
           !ReadNoFence( &other_impersonated ) &&
           !__atomic_load_n( &get_shared_changes( user_shared_data )->foreign_tokens, __ATOMIC_SEQ_CST );
}

static struct missing_key *missing_key_entry( const struct missing_key *key )
{
    unsigned int i, hash = HandleToULong( key->root ) ^ key->access;

    for (i = 0; i < key->len / sizeof(WCHAR); i++) hash = hash * 31 + key->name[i];
    return &missing_keys[(hash ^ (hash >> 16)) % MISSING_KEYS];
}

/* fill what the key is known by; FALSE for one that is not remembered */
static BOOL missing_key_init( struct missing_key *key, const OBJECT_ATTRIBUTES *attr, ACCESS_MASK access,
                              ULONG attributes )
{
    UINT_PTR index = (UINT_PTR)attr->RootDirectory >> 2;

    if (!win4wine_external_shell()) return FALSE;
    if (get_thread_data()->impersonating || ReadNoFence( &other_impersonated )) return FALSE;
    if (index >= MISSING_KEY_ROOTS) return FALSE;
    if (!attr->ObjectName->Length || attr->ObjectName->Length > sizeof(key->name)) return FALSE;
    key->changes    = __atomic_load_n( &get_shared_changes( user_shared_data )->registry_keys, __ATOMIC_SEQ_CST );
    key->root       = attr->RootDirectory;
    key->root_use   = __atomic_load_n( &missing_key_roots[index], __ATOMIC_SEQ_CST );
    key->access     = access;
    key->attributes = attributes;
    key->len        = attr->ObjectName->Length;
    memcpy( key->name, attr->ObjectName->Buffer, key->len );
    return TRUE;
}

static BOOL is_missing_key( const struct missing_key *key )
{
    const struct missing_key *entry = missing_key_entry( key );
    BOOL ret;

    if (pthread_mutex_trylock( &missing_keys_mutex )) return FALSE;
    ret = !memcmp( entry, key, offsetof( struct missing_key, name )) && !memcmp( entry->name, key->name, key->len );
    pthread_mutex_unlock( &missing_keys_mutex );
    return ret;
}

static void add_missing_key( const struct missing_key *key )
{
    if (pthread_mutex_trylock( &missing_keys_mutex )) return;
    memcpy( missing_key_entry( key ), key, offsetof( struct missing_key, name ) + key->len );
    pthread_mutex_unlock( &missing_keys_mutex );
}

/* Closed keys that wait to be opened again (win4wine)
 *
 * Explorer opens, reads and closes the same keys, dozens of times each. A
 * handle from NtOpenKeyEx is not closed but set aside, and the next caller who
 * opens the same key in the same way gets it. It has one owner at a time. To
 * the process it is closed: closing it again fails. A handle whose fate matters
 * beyond that is not set aside (forget_key_handle). */

#define KEY_HANDLES MISSING_KEY_ROOTS

/* one that is KEY_HANDLE_READ is not set aside, but its values are remembered */
enum key_handle_state { KEY_HANDLE_UNKNOWN, KEY_HANDLE_OPEN, KEY_HANDLE_ASIDE, KEY_HANDLE_READ };

static LONG key_handle_states[KEY_HANDLES];
static struct missing_key opened_keys[KEY_HANDLES];  /* what an open or set aside handle was opened by */
static HANDLE keys_aside[MISSING_KEYS];              /* by the same hash as missing_keys */

static HANDLE *key_aside_entry( const struct missing_key *key )
{
    return &keys_aside[missing_key_entry( key ) - missing_keys];
}

/* a new handle, which may be set aside when it is closed */
static void add_key_handle( HANDLE handle, const struct missing_key *key )
{
    UINT_PTR index = (UINT_PTR)handle >> 2;

    if (index >= KEY_HANDLES) return;
    memcpy( &opened_keys[index], key, offsetof( struct missing_key, name ) + key->len );
    __atomic_store_n( &key_handle_states[index], KEY_HANDLE_OPEN, __ATOMIC_SEQ_CST );
}

/* a new handle that has to be closed when it is closed */
static void add_read_handle( HANDLE handle )
{
    UINT_PTR index = (UINT_PTR)handle >> 2;

    if (index >= KEY_HANDLES || !win4wine_external_shell()) return;
    missing_keys_forget_root( handle );  /* another process may have closed the one before */
    __atomic_store_n( &key_handle_states[index], KEY_HANDLE_READ, __ATOMIC_SEQ_CST );
}

/* the handle has to be closed when it is closed */
void forget_key_handle( HANDLE handle )
{
    UINT_PTR index = (UINT_PTR)handle >> 2;
    LONG expected = KEY_HANDLE_OPEN;

    if (index < KEY_HANDLES)
        __atomic_compare_exchange_n( &key_handle_states[index], &expected, KEY_HANDLE_UNKNOWN, FALSE,
                                     __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST );
}

/* whether the handle is closed, as far as the process should know */
BOOL is_key_aside( HANDLE handle )
{
    UINT_PTR index = (UINT_PTR)handle >> 2;

    return index < KEY_HANDLES &&
           __atomic_load_n( &key_handle_states[index], __ATOMIC_SEQ_CST ) == KEY_HANDLE_ASIDE;
}

static HANDLE take_key_aside( const struct missing_key *key )
{
    HANDLE handle, *entry = key_aside_entry( key );
    const struct missing_key *opened;

    if (pthread_mutex_trylock( &missing_keys_mutex )) return 0;
    if ((handle = *entry))
    {
        opened = &opened_keys[(UINT_PTR)handle >> 2];
        if (!memcmp( opened, key, offsetof( struct missing_key, name )) && !memcmp( opened->name, key->name, key->len ))
        {
            *entry = 0;
            __atomic_store_n( &key_handle_states[(UINT_PTR)handle >> 2], KEY_HANDLE_OPEN, __ATOMIC_SEQ_CST );
        }
        else handle = 0;
    }
    pthread_mutex_unlock( &missing_keys_mutex );
    return handle;
}

/* NtClose: TRUE if there is nothing to close, with the status to return.
 * *handle becomes the one that had the place, which has to be closed. */
BOOL set_key_aside( HANDLE *handle, NTSTATUS *status )
{
    UINT_PTR index = (UINT_PTR)*handle >> 2;
    HANDLE *entry, former;
    struct missing_key *key;

    if (index >= KEY_HANDLES) return FALSE;
    *handle = (HANDLE)(index << 2);  /* the server ignores the low bits too */
    switch (__atomic_load_n( &key_handle_states[index], __ATOMIC_SEQ_CST ))
    {
    case KEY_HANDLE_UNKNOWN:
    case KEY_HANDLE_READ:
        return FALSE;
    case KEY_HANDLE_ASIDE:
        *status = STATUS_INVALID_HANDLE;
        return TRUE;
    }
    key = &opened_keys[index];
    if (key->changes != __atomic_load_n( &get_shared_changes( user_shared_data )->registry_keys, __ATOMIC_SEQ_CST ) ||
        pthread_mutex_trylock( &missing_keys_mutex ))
    {
        forget_key_handle( *handle );
        return FALSE;
    }
    if (key_handle_states[index] != KEY_HANDLE_OPEN)  /* another thread closes it too */
    {
        pthread_mutex_unlock( &missing_keys_mutex );
        *status = STATUS_INVALID_HANDLE;
        return TRUE;
    }
    entry = key_aside_entry( key );
    former = *entry;
    *entry = *handle;
    __atomic_store_n( &key_handle_states[index], KEY_HANDLE_ASIDE, __ATOMIC_SEQ_CST );
    if (former) __atomic_store_n( &key_handle_states[(UINT_PTR)former >> 2], KEY_HANDLE_UNKNOWN, __ATOMIC_SEQ_CST );
    pthread_mutex_unlock( &missing_keys_mutex );
    *status = STATUS_SUCCESS;
    *handle = former;
    return !former;
}

/* close what is set aside: a hive cannot be unloaded while keys in it are open */
static void close_keys_aside(void)
{
    unsigned int i, tries = 0;
    HANDLE handle;

    for (i = 0; i < MISSING_KEYS; i++)
    {
        while (pthread_mutex_trylock( &missing_keys_mutex ))
        {
            if (++tries > 1000) return;  /* a thread ended while it had the lock */
            usleep( 100 );
        }
        if ((handle = keys_aside[i]))
        {
            keys_aside[i] = 0;
            __atomic_store_n( &key_handle_states[(UINT_PTR)handle >> 2], KEY_HANDLE_UNKNOWN, __ATOMIC_SEQ_CST );
        }
        pthread_mutex_unlock( &missing_keys_mutex );
        if (handle) NtClose( handle );
    }
}

/* Values read before (win4wine), by the handle they were read with, until some
 * value or key changes anywhere. */

#define KNOWN_VALUES     1024
#define KNOWN_VALUE_NAME 48
#define KNOWN_VALUE_DATA 136

struct known_value
{
    HANDLE       handle;
    unsigned int use;       /* missing_key_roots of the handle */
    LONG         keys;      /* the server's counts of changes before the value was asked for */
    LONG         values;
    ULONG        len;       /* of the name in bytes */
    NTSTATUS     status;    /* success or STATUS_OBJECT_NAME_NOT_FOUND */
    int          type;
    ULONG        total;     /* length of the data */
    WCHAR        name[KNOWN_VALUE_NAME];
    BYTE         data[KNOWN_VALUE_DATA];
};

static struct known_value known_values[KNOWN_VALUES];

static struct known_value *known_value_entry( const struct known_value *value )
{
    unsigned int i, hash = HandleToULong( value->handle ) + value->use;

    for (i = 0; i < value->len / sizeof(WCHAR); i++) hash = hash * 31 + value->name[i];
    return &known_values[(hash ^ (hash >> 16)) % KNOWN_VALUES];
}

/* fill what the value is known by; FALSE for one that is not remembered */
static BOOL known_value_init( struct known_value *value, HANDLE handle, const UNICODE_STRING *name )
{
    UINT_PTR index = (UINT_PTR)handle >> 2;
    volatile struct shared_changes *changes;

    if (!win4wine_external_shell()) return FALSE;
    if (!index || index >= KEY_HANDLES || ((UINT_PTR)handle & 3)) return FALSE;
    if (name->Length > sizeof(value->name)) return FALSE;
    switch (__atomic_load_n( &key_handle_states[index], __ATOMIC_SEQ_CST ))
    {
    case KEY_HANDLE_UNKNOWN:
    case KEY_HANDLE_ASIDE:  /* closed, as far as the caller should know */
        return FALSE;
    }
    changes = get_shared_changes( user_shared_data );
    value->handle = handle;
    value->use    = __atomic_load_n( &missing_key_roots[index], __ATOMIC_SEQ_CST );
    value->keys   = __atomic_load_n( &changes->registry_keys, __ATOMIC_SEQ_CST );
    value->values = __atomic_load_n( &changes->registry_values, __ATOMIC_SEQ_CST );
    value->len    = name->Length;
    memcpy( value->name, name->Buffer, name->Length );
    return TRUE;
}

/* fill the rest */
static BOOL get_known_value( struct known_value *value )
{
    const struct known_value *entry = known_value_entry( value );
    BOOL ret;

    if (pthread_mutex_trylock( &missing_keys_mutex )) return FALSE;
    if ((ret = !memcmp( entry, value, offsetof( struct known_value, status )) &&
               !memcmp( entry->name, value->name, value->len )))
        *value = *entry;
    pthread_mutex_unlock( &missing_keys_mutex );
    return ret;
}

static void add_known_value( struct known_value *value, NTSTATUS status, int type, ULONG total, const void *data )
{
    value->status = status;
    value->type   = type;
    value->total  = total;
    if (total) memcpy( value->data, data, total );
    if (pthread_mutex_trylock( &missing_keys_mutex )) return;
    memcpy( known_value_entry( value ), value, offsetof( struct known_value, data ) + total );
    pthread_mutex_unlock( &missing_keys_mutex );
}

/* The values of the key that is being enumerated (win4wine). Who asks for the
 * second one will ask for all: they come in one reply, and are used until some
 * value or key changes anywhere. */

#define LISTED_VALUES_SIZE 32768

static void copy_key_value_info( KEY_VALUE_INFORMATION_CLASS info_class, void *info,
                                 DWORD length, int type, int name_len, int data_len );

static struct
{
    struct known_value id;      /* the key and the counts, without a name */
    ULONG              last;    /* index that was asked for last */
    ULONG              first;   /* index of the first value in data */
    ULONG              count;   /* number of values there */
    ULONG              total;   /* number of values of the key */
    ULONG              index;   /* the entry at pos */
    ULONG              pos;
    char              *data;
} listed_values;

static BOOL same_known_key( const struct known_value *a, const struct known_value *b )
{
    return a->handle == b->handle && a->use == b->use && a->keys == b->keys && a->values == b->values;
}

/* answer from the list; FALSE if the server has to be asked */
static BOOL get_listed_value( const struct known_value *id, ULONG index, KEY_VALUE_INFORMATION_CLASS info_class,
                              void *info, void *ptr, ULONG fixed_size, ULONG length, DWORD *result_len,
                              unsigned int *status, BOOL *more )
{
    const struct key_value_list_entry *entry;
    ULONG namelen, total;
    BOOL ret = FALSE;

    *more = FALSE;
    if (pthread_mutex_trylock( &missing_keys_mutex )) return FALSE;
    if (!same_known_key( &listed_values.id, id )) goto done;
    *more = listed_values.last == index - 1;
    if (index < listed_values.first || !listed_values.count) goto done;
    if (index >= listed_values.first + listed_values.count)
    {
        if (listed_values.first + listed_values.count != listed_values.total) goto done;
        *status = STATUS_NO_MORE_ENTRIES;
        ret = TRUE;
        goto done;
    }
    if (index < listed_values.index)
    {
        listed_values.index = listed_values.first;
        listed_values.pos = 0;
    }
    for (;;)
    {
        entry = (const struct key_value_list_entry *)(listed_values.data + listed_values.pos);
        if (listed_values.index == index) break;
        listed_values.pos += key_value_list_entry_size( entry->namelen, entry->datalen );
        listed_values.index++;
    }
    namelen = info_class == KeyValuePartialInformation ? 0 : entry->namelen;
    total = namelen + (info_class == KeyValueBasicInformation ? 0 : entry->datalen);
    if (length < fixed_size + total)  /* the server knows what to give then */
    {
        *more = FALSE;
        goto done;
    }
    memcpy( ptr, (const char *)(entry + 1) + entry->namelen - namelen, total );
    copy_key_value_info( info_class, info, length, entry->type, namelen, total - namelen );
    *result_len = fixed_size + total;
    listed_values.last = index;
    *status = STATUS_SUCCESS;
    ret = TRUE;
done:
    pthread_mutex_unlock( &missing_keys_mutex );
    return ret;
}

/* get the values from index on */
static BOOL list_values( const struct known_value *id, ULONG index )
{
    char *data = malloc( LISTED_VALUES_SIZE ), *former = data;
    ULONG count = 0, total = 0;

    if (!data) return FALSE;
    SERVER_START_REQ( enum_key_value )
    {
        req->hkey       = wine_server_obj_handle( id->handle );
        req->index      = index;
        req->info_class = KEY_VALUE_LIST_INFORMATION;
        wine_server_set_reply( req, data, LISTED_VALUES_SIZE );
        if (!wine_server_call( req ))
        {
            count = reply->type;
            total = reply->total;
        }
    }
    SERVER_END_REQ;

    if (count && !pthread_mutex_trylock( &missing_keys_mutex ))
    {
        former = listed_values.data;
        listed_values.id    = *id;
        listed_values.last  = index - 1;
        listed_values.first = listed_values.index = index;
        listed_values.count = count;
        listed_values.total = total;
        listed_values.pos   = 0;
        listed_values.data  = data;
        pthread_mutex_unlock( &missing_keys_mutex );
    }
    else count = 0;
    free( former );
    return count != 0;
}

/* the server gave a value: the next one may be asked for now */
static void value_enumerated( const struct known_value *id, ULONG index )
{
    if (pthread_mutex_trylock( &missing_keys_mutex )) return;
    if (!same_known_key( &listed_values.id, id ))
    {
        listed_values.id    = *id;
        listed_values.count = 0;
    }
    listed_values.last = index;
    pthread_mutex_unlock( &missing_keys_mutex );
}

/* The values of keys that are read by name (win4wine). Who reads a second value
 * of a key will read more, and as many that are not there: Windows 7's Explorer
 * reads some seventeen of each folder type. They come in one reply too. */

#define QUERIED_KEYS 16

static struct queried_key
{
    struct known_value id;        /* the key and the counts, without a name */
    BOOL               listed;    /* data has been asked for */
    BOOL               complete;  /* a value that is not in data is not there */
    ULONG              count;     /* number of values in data */
    char              *data;
} queried_keys[QUERIED_KEYS];

static BOOL same_name( const WCHAR *a, const WCHAR *b, ULONG len )
{
    ULONG i;

    for (i = 0; i < len / sizeof(WCHAR); i++)
        if (a[i] != b[i] && towupper( a[i] ) != towupper( b[i] )) return FALSE;
    return TRUE;
}

/* look the value up in the list of its key, and get that for the second value;
 * FALSE if the server has to be asked. Only as much of the data as fits. */
static BOOL get_queried_value( const struct known_value *id, void *data, ULONG size,
                               NTSTATUS *status, int *type, ULONG *total )
{
    struct queried_key *key = &queried_keys[((UINT_PTR)id->handle >> 2) % QUERIED_KEYS];
    const struct key_value_list_entry *entry;
    BOOL list, ret = FALSE;
    ULONG i, pos;

    if (pthread_mutex_trylock( &missing_keys_mutex )) return FALSE;
    if (!same_known_key( &key->id, id ))
    {
        free( key->data );
        memset( key, 0, sizeof(*key) );
        key->id = *id;
        goto done;
    }
    if ((list = !key->listed)) key->listed = TRUE;
    if (list)
    {
        char *buffer;
        ULONG count = 0, count_all = 0, len = 0;

        /* the server does not wait for anything here */
        if (!(buffer = malloc( LISTED_VALUES_SIZE ))) goto done;
        SERVER_START_REQ( enum_key_value )
        {
            req->hkey       = wine_server_obj_handle( id->handle );
            req->index      = 0;
            req->info_class = KEY_VALUE_LIST_INFORMATION;
            wine_server_set_reply( req, buffer, LISTED_VALUES_SIZE );
            if (!(*status = wine_server_call( req )))
            {
                count     = reply->type;
                count_all = reply->total;
                len       = wine_server_reply_size( reply );
            }
        }
        SERVER_END_REQ;
        key->count    = count;
        key->complete = *status == STATUS_NO_MORE_ENTRIES || (!*status && count == count_all);
        if (!count || !(key->data = realloc( buffer, len ))) key->data = buffer;
    }
    for (i = pos = 0; i < key->count; i++)
    {
        entry = (const struct key_value_list_entry *)(key->data + pos);
        if (entry->namelen == id->len && same_name( (const WCHAR *)(entry + 1), id->name, id->len ))
        {
            ULONG copy = data ? min( size, entry->datalen ) : 0;

            if (copy && !virtual_check_buffer_for_write( data, copy )) goto done;
            if (copy) memcpy( data, (const char *)(entry + 1) + entry->namelen, copy );
            *status = STATUS_SUCCESS;
            *type   = entry->type;
            *total  = entry->datalen;
            ret = TRUE;
            goto done;
        }
        pos += key_value_list_entry_size( entry->namelen, entry->datalen );
    }
    if (key->complete)
    {
        *status = STATUS_OBJECT_NAME_NOT_FOUND;
        ret = TRUE;
    }
done:
    pthread_mutex_unlock( &missing_keys_mutex );
    return ret;
}

/******************************************************************************
 *              NtOpenKeyEx  (NTDLL.@)
 */
NTSTATUS WINAPI NtOpenKeyEx( HANDLE *key, ACCESS_MASK access, const OBJECT_ATTRIBUTES *attr, ULONG options )
{
    struct missing_key missing;
    unsigned int ret;
    BOOL remember, hive;
    ULONG attributes;

    *key = 0;
    if (attr->Length != sizeof(*attr)) return STATUS_INVALID_PARAMETER;
    if (attr->ObjectName->Length & 1) return STATUS_OBJECT_NAME_INVALID;

    TRACE( "(%p,%s,%x,%p)\n", attr->RootDirectory, debugstr_us(attr->ObjectName), access, key );

    if (options & ~REG_OPTION_OPEN_LINK) FIXME( "options %x not implemented\n", options );

    attributes = attr->Attributes | OBJ_CASE_INSENSITIVE;

    if ((remember = missing_key_init( &missing, attr, access, attributes )) && is_missing_key( &missing ))
    {
        TRACE( "<- still missing\n" );
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }
    if (remember && (*key = take_key_aside( &missing )))
    {
        TRACE( "<- %p again\n", *key );
        return STATUS_SUCCESS;
    }

    SERVER_START_REQ( open_key )
    {
        req->parent     = wine_server_obj_handle( attr->RootDirectory );
        req->access     = access;
        req->attributes = attributes;
        wine_server_add_data( req, attr->ObjectName->Buffer, attr->ObjectName->Length );
        ret = wine_server_call( req );
        *key = wine_server_ptr_handle( reply->hkey );
        hive = reply->hive;  /* others may want to unload it: it has to be closed */
    }
    SERVER_END_REQ;
    if (remember && ret == STATUS_OBJECT_NAME_NOT_FOUND) add_missing_key( &missing );
    if (remember && !ret && !hive && !(attributes & OBJ_INHERIT)) add_key_handle( *key, &missing );
    else if (!ret) add_read_handle( *key );
    TRACE("<- %p\n", *key);
    return ret;
}


/******************************************************************************
 *              NtOpenKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtOpenKey( HANDLE *key, ACCESS_MASK access, const OBJECT_ATTRIBUTES *attr )
{
    return NtOpenKeyEx( key, access, attr, 0 );
}


/******************************************************************************
 *              NtOpenKeyTransactedEx  (NTDLL.@)
 */
NTSTATUS WINAPI NtOpenKeyTransactedEx( HANDLE *key, ACCESS_MASK access, const OBJECT_ATTRIBUTES *attr,
                                       ULONG options, HANDLE transaction )
{
    FIXME( "(%p %x %p %x %p) semi-stub\n", key, access, attr, options, transaction );
    return NtOpenKeyEx( key, access, attr, options );
}


/******************************************************************************
 *              NtOpenKeyTransacted  (NTDLL.@)
 */
NTSTATUS WINAPI NtOpenKeyTransacted( HANDLE *key, ACCESS_MASK access, const OBJECT_ATTRIBUTES *attr,
                                     HANDLE transaction )
{
    return NtOpenKeyTransactedEx( key, access, attr, 0, transaction );
}


/******************************************************************************
 *              NtDeleteKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtDeleteKey( HANDLE key )
{
    unsigned int ret;

    TRACE( "(%p)\n", key );

    SERVER_START_REQ( delete_key )
    {
        req->hkey = wine_server_obj_handle( key );
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtRenameKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtRenameKey( HANDLE key, UNICODE_STRING *name )
{
    unsigned int ret;

    TRACE( "(%p %s)\n", key, debugstr_us(name) );

    if (!name) return STATUS_ACCESS_VIOLATION;
    if (!name->Buffer || !name->Length) return STATUS_INVALID_PARAMETER;

    SERVER_START_REQ( rename_key )
    {
        req->hkey = wine_server_obj_handle( key );
        wine_server_add_data( req, name->Buffer, name->Length );
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *     enumerate_key
 *
 * Implementation of NtQueryKey and NtEnumerateKey
 */
static NTSTATUS enumerate_key( HANDLE handle, int index, KEY_INFORMATION_CLASS info_class,
                               void *info, DWORD length, DWORD *result_len )

{
    unsigned int ret;
    void *data_ptr;
    size_t fixed_size;

    switch (info_class)
    {
    case KeyBasicInformation:  data_ptr = ((KEY_BASIC_INFORMATION *)info)->Name; break;
    case KeyFullInformation:   data_ptr = ((KEY_FULL_INFORMATION *)info)->Class; break;
    case KeyNodeInformation:   data_ptr = ((KEY_NODE_INFORMATION *)info)->Name;  break;
    case KeyNameInformation:   data_ptr = ((KEY_NAME_INFORMATION *)info)->Name;  break;
    case KeyCachedInformation: data_ptr = ((KEY_CACHED_INFORMATION *)info)+1;    break;
    default:
        FIXME( "Information class %d not implemented\n", info_class );
        return STATUS_INVALID_PARAMETER;
    }
    fixed_size = (char *)data_ptr - (char *)info;

    SERVER_START_REQ( enum_key )
    {
        req->hkey       = wine_server_obj_handle( handle );
        req->index      = index;
        req->info_class = info_class;
        if (length > fixed_size) wine_server_set_reply( req, data_ptr, length - fixed_size );
        if (!(ret = wine_server_call( req )))
        {
            switch (info_class)
            {
            case KeyBasicInformation:
            {
                KEY_BASIC_INFORMATION keyinfo;
                keyinfo.LastWriteTime.QuadPart = reply->modif;
                keyinfo.TitleIndex = 0;
                keyinfo.NameLength = reply->namelen;
                memcpy( info, &keyinfo, min( length, fixed_size ) );
            break;
            }

            case KeyFullInformation:
            {
                KEY_FULL_INFORMATION keyinfo;
                keyinfo.LastWriteTime.QuadPart = reply->modif;
                keyinfo.TitleIndex = 0;
                keyinfo.ClassLength = wine_server_reply_size(reply);
                keyinfo.ClassOffset = keyinfo.ClassLength ? fixed_size : -1;
                keyinfo.SubKeys = reply->subkeys;
                keyinfo.MaxNameLen = reply->max_subkey;
                keyinfo.MaxClassLen = reply->max_class;
                keyinfo.Values = reply->values;
                keyinfo.MaxValueNameLen = reply->max_value;
                keyinfo.MaxValueDataLen = reply->max_data;
                memcpy( info, &keyinfo, min( length, fixed_size ) );
                break;
            }

            case KeyNodeInformation:
            {
                KEY_NODE_INFORMATION keyinfo;
                keyinfo.LastWriteTime.QuadPart = reply->modif;
                keyinfo.TitleIndex = 0;
                if (reply->namelen < wine_server_reply_size(reply))
                {
                    keyinfo.ClassLength = wine_server_reply_size(reply) - reply->namelen;
                    keyinfo.ClassOffset = fixed_size + reply->namelen;
                }
                else
                {
                    keyinfo.ClassLength = 0;
                    keyinfo.ClassOffset = -1;
                }
                keyinfo.NameLength = reply->namelen;
                memcpy( info, &keyinfo, min( length, fixed_size ) );
                break;
            }

            case KeyNameInformation:
            {
                KEY_NAME_INFORMATION keyinfo;
                keyinfo.NameLength = reply->namelen;
                memcpy( info, &keyinfo, min( length, fixed_size ) );
                break;
            }

            case KeyCachedInformation:
            {
                KEY_CACHED_INFORMATION keyinfo;
                keyinfo.LastWriteTime.QuadPart = reply->modif;
                keyinfo.TitleIndex = 0;
                keyinfo.SubKeys = reply->subkeys;
                keyinfo.MaxNameLen = reply->max_subkey;
                keyinfo.Values = reply->values;
                keyinfo.MaxValueNameLen = reply->max_value;
                keyinfo.MaxValueDataLen = reply->max_data;
                keyinfo.NameLength = reply->namelen;
                memcpy( info, &keyinfo, min( length, fixed_size ) );
                break;
            }

            default:
                break;
            }
            *result_len = fixed_size + reply->total;
            if (length < fixed_size) ret = STATUS_BUFFER_TOO_SMALL;
            else if (length < *result_len) ret = STATUS_BUFFER_OVERFLOW;
        }
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtEnumerateKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtEnumerateKey( HANDLE handle, ULONG index, KEY_INFORMATION_CLASS info_class,
                                void *info, DWORD length, DWORD *result_len )
{
    /* -1 means query key, so avoid it here */
    if (index == (ULONG)-1) return STATUS_NO_MORE_ENTRIES;
    return enumerate_key( handle, index, info_class, info, length, result_len );
}


/******************************************************************************
 *              NtQueryKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtQueryKey( HANDLE handle, KEY_INFORMATION_CLASS info_class,
                            void *info, DWORD length, DWORD *result_len )
{
    return enumerate_key( handle, -1, info_class, info, length, result_len );
}


/******************************************************************************
 *              NtSetInformationKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtSetInformationKey( HANDLE key, int class, void *info, ULONG length )
{
    FIXME( "(%p,0x%08x,%p,0x%08x) stub\n", key, class, info, length );
    return STATUS_SUCCESS;
}


/* fill the key value info structure for a specific info class */
static void copy_key_value_info( KEY_VALUE_INFORMATION_CLASS info_class, void *info,
                                 DWORD length, int type, int name_len, int data_len )
{
    switch (info_class)
    {
    case KeyValueBasicInformation:
    {
        KEY_VALUE_BASIC_INFORMATION keyinfo;
        keyinfo.TitleIndex = 0;
        keyinfo.Type       = type;
        keyinfo.NameLength = name_len;
        length = min( length, (char *)keyinfo.Name - (char *)&keyinfo );
        memcpy( info, &keyinfo, length );
        break;
    }

    case KeyValueFullInformation:
    {
        KEY_VALUE_FULL_INFORMATION keyinfo;
        keyinfo.TitleIndex = 0;
        keyinfo.Type       = type;
        keyinfo.DataOffset = (char *)keyinfo.Name - (char *)&keyinfo + name_len;
        keyinfo.DataLength = data_len;
        keyinfo.NameLength = name_len;
        length = min( length, (char *)keyinfo.Name - (char *)&keyinfo );
        memcpy( info, &keyinfo, length );
        break;
    }

    case KeyValuePartialInformation:
    {
        KEY_VALUE_PARTIAL_INFORMATION keyinfo;
        keyinfo.TitleIndex = 0;
        keyinfo.Type       = type;
        keyinfo.DataLength = data_len;
        length = min( length, (char *)keyinfo.Data - (char *)&keyinfo );
        memcpy( info, &keyinfo, length );
        break;
    }

    case KeyValuePartialInformationAlign64:
    {
        KEY_VALUE_PARTIAL_INFORMATION_ALIGN64 keyinfo;
        keyinfo.Type       = type;
        keyinfo.DataLength = data_len;
        length = min( length, (char *)keyinfo.Data - (char *)&keyinfo );
        memcpy( info, &keyinfo, length );
        break;
    }

    default:
        break;
    }
}


/******************************************************************************
 *              NtEnumerateValueKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtEnumerateValueKey( HANDLE handle, ULONG index, KEY_VALUE_INFORMATION_CLASS info_class,
                                     void *info, DWORD length, DWORD *result_len )
{
    unsigned int ret;
    void *ptr;
    size_t fixed_size;
    UNICODE_STRING no_name = { 0 };
    struct known_value id;
    BOOL remember, more;

    TRACE( "(%p,%u,%d,%p,%d)\n", handle, index, info_class, info, length );

    /* compute the length we want to retrieve */
    switch (info_class)
    {
    case KeyValueBasicInformation:   ptr = ((KEY_VALUE_BASIC_INFORMATION *)info)->Name; break;
    case KeyValueFullInformation:    ptr = ((KEY_VALUE_FULL_INFORMATION *)info)->Name; break;
    case KeyValuePartialInformation: ptr = ((KEY_VALUE_PARTIAL_INFORMATION *)info)->Data; break;
    default:
        FIXME( "Information class %d not implemented\n", info_class );
        return STATUS_INVALID_PARAMETER;
    }
    fixed_size = (char *)ptr - (char *)info;

    if ((remember = known_value_init( &id, handle, &no_name )) && index)
    {
        if (get_listed_value( &id, index, info_class, info, ptr, fixed_size, length, result_len, &ret, &more ))
            return ret;
        if (more && list_values( &id, index ) &&
            get_listed_value( &id, index, info_class, info, ptr, fixed_size, length, result_len, &ret, &more ))
            return ret;
    }

    SERVER_START_REQ( enum_key_value )
    {
        req->hkey       = wine_server_obj_handle( handle );
        req->index      = index;
        req->info_class = info_class;
        if (length > fixed_size) wine_server_set_reply( req, ptr, length - fixed_size );
        if (!(ret = wine_server_call( req )))
        {
            copy_key_value_info( info_class, info, length, reply->type, reply->namelen,
                                 wine_server_reply_size(reply) - reply->namelen );
            *result_len = fixed_size + reply->total;
            if (length < *result_len) ret = STATUS_BUFFER_OVERFLOW;
        }
    }
    SERVER_END_REQ;
    if (remember && !ret) value_enumerated( &id, index );
    return ret;
}


/******************************************************************************
 *              NtQueryValueKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtQueryValueKey( HANDLE handle, const UNICODE_STRING *name,
                                 KEY_VALUE_INFORMATION_CLASS info_class,
                                 void *info, DWORD length, DWORD *result_len )
{
    unsigned int ret;
    UCHAR *data_ptr;
    unsigned int fixed_size, min_size;
    struct known_value value;
    BOOL remember;
    NTSTATUS status;
    ULONG total;
    int type;

    TRACE( "(%p,%s,%d,%p,%d)\n", handle, debugstr_us(name), info_class, info, length );

    if (name->Length > MAX_VALUE_LENGTH) return STATUS_OBJECT_NAME_NOT_FOUND;

    /* compute the length we want to retrieve */
    switch(info_class)
    {
    case KeyValueBasicInformation:
    {
        KEY_VALUE_BASIC_INFORMATION *basic_info = info;
        min_size = FIELD_OFFSET(KEY_VALUE_BASIC_INFORMATION, Name);
        fixed_size = min_size + name->Length;
        if (min_size < length)
            memcpy(basic_info->Name, name->Buffer, min(length - min_size, name->Length));
        data_ptr = NULL;
        break;
    }

    case KeyValueFullInformation:
    {
        KEY_VALUE_FULL_INFORMATION *full_info = info;
        min_size = FIELD_OFFSET(KEY_VALUE_FULL_INFORMATION, Name);
        fixed_size = min_size + name->Length;
        if (min_size < length)
            memcpy(full_info->Name, name->Buffer, min(length - min_size, name->Length));
        data_ptr = (UCHAR *)full_info->Name + name->Length;
        break;
    }

    case KeyValuePartialInformation:
        min_size = fixed_size = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data);
        data_ptr = ((KEY_VALUE_PARTIAL_INFORMATION *)info)->Data;
        break;

    case KeyValuePartialInformationAlign64:
        min_size = fixed_size = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION_ALIGN64, Data);
        data_ptr = ((KEY_VALUE_PARTIAL_INFORMATION_ALIGN64 *)info)->Data;
        break;

    default:
        FIXME( "Information class %d not implemented\n", info_class );
        return STATUS_INVALID_PARAMETER;
    }

    if ((remember = known_value_init( &value, handle, name )) && get_known_value( &value ))
    {
        if (value.status) return value.status;
        if (length > fixed_size && data_ptr) memcpy( data_ptr, value.data, min( length - fixed_size, value.total ));
        copy_key_value_info( info_class, info, length, value.type, name->Length, value.total );
        *result_len = fixed_size + (info_class == KeyValueBasicInformation ? 0 : value.total);
        if (length < min_size) return STATUS_BUFFER_TOO_SMALL;
        return length < *result_len ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }

    if (remember && get_queried_value( &value, data_ptr, length > fixed_size ? length - fixed_size : 0,
                                       &status, &type, &total ))
    {
        if (status) return status;
        copy_key_value_info( info_class, info, length, type, name->Length, total );
        *result_len = fixed_size + (info_class == KeyValueBasicInformation ? 0 : total);
        if (length < min_size) return STATUS_BUFFER_TOO_SMALL;
        return length < *result_len ? STATUS_BUFFER_OVERFLOW : STATUS_SUCCESS;
    }

    SERVER_START_REQ( get_key_value )
    {
        req->hkey = wine_server_obj_handle( handle );
        wine_server_add_data( req, name->Buffer, name->Length );
        if (length > fixed_size && data_ptr) wine_server_set_reply( req, data_ptr, length - fixed_size );
        if (!(ret = wine_server_call( req )))
        {
            copy_key_value_info( info_class, info, length, reply->type,
                                 name->Length, reply->total );
            *result_len = fixed_size + (info_class == KeyValueBasicInformation ? 0 : reply->total);
            if (length < min_size) ret = STATUS_BUFFER_TOO_SMALL;
            else if (length < *result_len) ret = STATUS_BUFFER_OVERFLOW;
            if (remember && !ret && data_ptr && reply->total <= sizeof(value.data))
                add_known_value( &value, ret, reply->type, reply->total, data_ptr );
        }
        else if (remember && ret == STATUS_OBJECT_NAME_NOT_FOUND) add_known_value( &value, ret, 0, 0, NULL );
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtQueryMultipleValueKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtQueryMultipleValueKey( HANDLE key, KEY_MULTIPLE_VALUE_INFORMATION *info,
                                         ULONG count, void *buffer, ULONG length, ULONG *retlen )
{
    FIXME( "(%p,%p,0x%08x,%p,0x%08x,%p) stub!\n", key, info, count, buffer, length, retlen );
    return STATUS_SUCCESS;
}


/******************************************************************************
 *              NtSetValueKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtSetValueKey( HANDLE key, const UNICODE_STRING *name, ULONG index,
                               ULONG type, const void *data, ULONG count )
{
    unsigned int ret;

    TRACE( "(%p,%s,%d,%p,%d)\n", key, debugstr_us(name), type, data, count );

    if (name->Length > MAX_VALUE_LENGTH) return STATUS_INVALID_PARAMETER;

    SERVER_START_REQ( set_key_value )
    {
        req->hkey    = wine_server_obj_handle( key );
        req->type    = type;
        req->namelen = name->Length;
        wine_server_add_data( req, name->Buffer, name->Length );
        wine_server_add_data( req, data, count );
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtDeleteValueKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtDeleteValueKey( HANDLE key, const UNICODE_STRING *name )
{
    unsigned int ret;

    TRACE( "(%p,%s)\n", key, debugstr_us(name) );

    if (name->Length > MAX_VALUE_LENGTH) return STATUS_OBJECT_NAME_NOT_FOUND;

    SERVER_START_REQ( delete_key_value )
    {
        req->hkey = wine_server_obj_handle( key );
        wine_server_add_data( req, name->Buffer, name->Length );
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtNotifyChangeMultipleKeys  (NTDLL.@)
 */
NTSTATUS WINAPI NtNotifyChangeMultipleKeys( HANDLE key, ULONG count, OBJECT_ATTRIBUTES *attr,
                                            HANDLE event, PIO_APC_ROUTINE apc, void *apc_context,
                                            IO_STATUS_BLOCK *io, ULONG filter, BOOLEAN subtree,
                                            void *buffer, ULONG length, BOOLEAN async )
{
    unsigned int ret;

    TRACE( "(%p,%u,%p,%p,%p,%p,%p,0x%08x, 0x%08x,%p,0x%08x,0x%08x)\n",
           key, count, attr, event, apc, apc_context, io,
           filter, async, buffer, length, subtree );

    if (count || attr || apc || apc_context || buffer || length)
        FIXME( "Unimplemented optional parameter\n" );

    if (!async)
    {
        OBJECT_ATTRIBUTES attr;
        InitializeObjectAttributes( &attr, NULL, 0, NULL, NULL );
        ret = NtCreateEvent( &event, EVENT_ALL_ACCESS, &attr, SynchronizationEvent, FALSE );
        if (ret) return ret;
    }

    forget_key_handle( key );  /* closing it ends the notification */

    SERVER_START_REQ( set_registry_notification )
    {
        req->hkey    = wine_server_obj_handle( key );
        req->event   = wine_server_obj_handle( event );
        req->subtree = subtree;
        req->filter  = filter;
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;

    if (!async)
    {
        if (ret == STATUS_PENDING) ret = NtWaitForSingleObject( event, FALSE, NULL );
        NtClose( event );
    }
    return ret;
}


/******************************************************************************
 *              NtNotifyChangeKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtNotifyChangeKey( HANDLE key, HANDLE event, PIO_APC_ROUTINE apc, void *apc_context,
                                   IO_STATUS_BLOCK *io, ULONG filter, BOOLEAN subtree,
                                   void *buffer, ULONG length, BOOLEAN async )
{
    return NtNotifyChangeMultipleKeys( key, 0, NULL, event, apc, apc_context,
                                       io, filter, subtree, buffer, length, async );
}


/******************************************************************************
 *              NtFlushKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtFlushKey( HANDLE key )
{
    unsigned int ret;

    TRACE( "key=%p\n", key );

    SERVER_START_REQ( flush_key )
    {
	req->hkey = wine_server_obj_handle( key );
	ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtLoadKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtLoadKey( const OBJECT_ATTRIBUTES *attr, OBJECT_ATTRIBUTES *file )
{
    TRACE( "(%p,%p)\n", attr, file );
    return NtLoadKeyEx( attr, file, 0, 0, 0, 0, NULL, NULL );
}

/******************************************************************************
 *              NtLoadKey2  (NTDLL.@)
 */
NTSTATUS WINAPI NtLoadKey2( const OBJECT_ATTRIBUTES *attr, OBJECT_ATTRIBUTES *file, ULONG flags )
{
    return NtLoadKeyEx( attr, file, flags, 0, 0, 0, NULL, NULL );
}

/******************************************************************************
 *              NtLoadKeyEx  (NTDLL.@)
 */
NTSTATUS WINAPI NtLoadKeyEx( const OBJECT_ATTRIBUTES *attr, OBJECT_ATTRIBUTES *file, ULONG flags, HANDLE trustkey,
                             HANDLE event, ACCESS_MASK access, HANDLE *roothandle, IO_STATUS_BLOCK *iostatus )
{
    unsigned int ret;
    HANDLE key;
    data_size_t len;
    struct object_attributes *objattr;
    char *unix_name;
    UNICODE_STRING nt_name;
    OBJECT_ATTRIBUTES new_attr = *file;

    TRACE( "(%p,%p,0x%x,%p,%p,0x%x,%p,%p)\n",
           attr, file, flags, trustkey, event, access, roothandle, iostatus );

    if (flags) FIXME( "flags %x not handled\n", flags );
    if (trustkey) FIXME("trustkey parameter not supported\n");
    if (event) FIXME("event parameter not supported\n");
    if (access) FIXME("access parameter not supported\n");
    if (roothandle) FIXME("roothandle is not filled\n");
    if (iostatus) FIXME("iostatus is not filled\n");

    if (!(ret = get_nt_and_unix_names( &new_attr, &nt_name, &unix_name, FILE_OPEN, FALSE )))
    {
        ret = open_unix_file( &key, unix_name, GENERIC_READ | SYNCHRONIZE,
                              &new_attr, 0, 0, FILE_OPEN, 0, NULL, 0 );
    }
    free( unix_name );
    free( nt_name.Buffer );

    if (ret) return ret;

    if ((ret = wine_server_alloc_object_attributes( attr, &objattr, &len ))) return ret;
    objattr->attributes |= OBJ_OPENIF | OBJ_CASE_INSENSITIVE;

    SERVER_START_REQ( load_registry )
    {
        req->file = wine_server_obj_handle( key );
        wine_server_add_data( req, objattr, len );
        ret = wine_server_call( req );
        if (ret == STATUS_OBJECT_NAME_EXISTS) ret = STATUS_SUCCESS;
    }
    SERVER_END_REQ;

    NtClose( key );
    free( objattr );
    return ret;
}

/******************************************************************************
 *              NtUnloadKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtUnloadKey( OBJECT_ATTRIBUTES *attr )
{
    unsigned int ret;

    TRACE( "(%p)\n", attr );

    if (!attr || !attr->ObjectName) return STATUS_ACCESS_VIOLATION;
    if (attr->Length != sizeof(*attr)) return STATUS_INVALID_PARAMETER;
    if (attr->ObjectName->Length & 1) return STATUS_OBJECT_NAME_INVALID;

    close_keys_aside();

    SERVER_START_REQ( unload_registry )
    {
        req->parent     = wine_server_obj_handle( attr->RootDirectory );
        req->attributes = attr->Attributes;
        wine_server_add_data( req, attr->ObjectName->Buffer, attr->ObjectName->Length );
        ret = wine_server_call(req);
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtSaveKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtSaveKey( HANDLE key, HANDLE file )
{
    unsigned int ret;

    TRACE( "(%p,%p)\n", key, file );

    SERVER_START_REQ( save_registry )
    {
        req->hkey = wine_server_obj_handle( key );
        req->file = wine_server_obj_handle( file );
        ret = wine_server_call( req );
    }
    SERVER_END_REQ;
    return ret;
}


/******************************************************************************
 *              NtRestoreKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtRestoreKey( HANDLE key, HANDLE file, ULONG flags )
{
    FIXME( "(%p,%p,0x%08x) stub\n", key, file, flags );
    return STATUS_SUCCESS;
}


/******************************************************************************
 *              NtReplaceKey  (NTDLL.@)
 */
NTSTATUS WINAPI NtReplaceKey( OBJECT_ATTRIBUTES *attr, HANDLE key, OBJECT_ATTRIBUTES *replace )
{
    FIXME( "(%s,%p,%s),stub!\n", debugstr_us(attr->ObjectName), key, debugstr_us(replace->ObjectName) );
    return STATUS_SUCCESS;
}

/******************************************************************************
 *              NtQueryLicenseValue  (NTDLL.@)
 *
 * NOTES
 *  On Windows all license properties are stored in a single key, but
 *  unless there is some app which explicitly depends on that, there is
 *  no good reason to reproduce that.
 */
NTSTATUS WINAPI NtQueryLicenseValue( const UNICODE_STRING *name, ULONG *type,
                                     void *data, ULONG length, ULONG *retlen )
{
    static const WCHAR nameW[] = {'\\','R','e','g','i','s','t','r','y','\\',
                                  'M','a','c','h','i','n','e','\\',
                                  'S','o','f','t','w','a','r','e','\\',
                                  'W','i','n','e','\\','L','i','c','e','n','s','e',
                                  'I','n','f','o','r','m','a','t','i','o','n',0};
    UNICODE_STRING keyW = RTL_CONSTANT_STRING( nameW );
    KEY_VALUE_PARTIAL_INFORMATION *info;
    NTSTATUS status = STATUS_OBJECT_NAME_NOT_FOUND;
    DWORD info_length, count;
    OBJECT_ATTRIBUTES attr;
    HANDLE key;

    if (!name || !name->Buffer || !name->Length || !retlen) return STATUS_INVALID_PARAMETER;

    info_length = FIELD_OFFSET( KEY_VALUE_PARTIAL_INFORMATION, Data ) + length;
    if (!(info = malloc( info_length ))) return STATUS_NO_MEMORY;

    InitializeObjectAttributes( &attr, &keyW, 0, 0, NULL );

    /* @@ Wine registry key: HKLM\Software\Wine\LicenseInformation */
    if (!NtOpenKey( &key, KEY_READ, &attr ))
    {
        status = NtQueryValueKey( key, name, KeyValuePartialInformation, info, info_length, &count );
        if (!status || status == STATUS_BUFFER_OVERFLOW)
        {
            if (type) *type = info->Type;
            *retlen = info->DataLength;
            if (status == STATUS_BUFFER_OVERFLOW)
                status = STATUS_BUFFER_TOO_SMALL;
            else
                memcpy( data, info->Data, info->DataLength );
        }
        NtClose( key );
    }

    if (status == STATUS_OBJECT_NAME_NOT_FOUND)
        FIXME( "License key %s not found\n", debugstr_w(name->Buffer) );

    free( info );
    return status;
}
