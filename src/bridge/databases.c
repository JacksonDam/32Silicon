#include "bridge.h"
#include "handles.h"

#include <db.h>
#include <errno.h>
#include <fcntl.h>
#include <ndbm.h>
#include <stdlib.h>
#include <string.h>

/* the guest's DB holds the access functions, so each has an address of its own */

enum { G_DB_SIZE = 36, G_DB_INTERNAL = 28 };

struct buffer {
    uint32_t guest, size;
};

struct database {
    DB *host;
    struct buffer key, data;
    uint32_t compare, prefix, hash;
};

static _Thread_local struct database *current;

static uint32_t kept(struct buffer *b, const void *data, size_t size)
{
    if (h_in_guest(data)) return h2g(data);
    if (!b->guest || size > b->size) {
        if (b->guest) gfree(b->guest);
        b->size = (uint32_t)(size < 256 ? 256 : size * 2);
        b->guest = gmalloc(b->size);
    }
    if (size) memcpy(g2h(b->guest), data, size);
    return b->guest;
}

static DBT item_in(uint32_t guest)
{
    return guest ? (DBT){gp(gr32(guest)), gr32(guest + 4)} : (DBT){NULL, 0};
}

static void item_out(uint32_t guest, struct buffer *b, const DBT *item)
{
    if (!guest) return;
    gw32(guest, item->data ? kept(b, item->data, item->size) : 0);
    gw32(guest + 4, (uint32_t)item->size);
}

static uint32_t two_items(uint32_t function, const DBT *a, const DBT *b)
{
    uint32_t cells = gmalloc((uint32_t)(16 + a->size + 16 + b->size)), first = cells + 16, second = (uint32_t)(first + a->size + 15) & ~15u;
    memcpy(g2h(first), a->data, a->size);
    memcpy(g2h(second), b->data, b->size);
    gw32(cells, first);
    gw32(cells + 4, (uint32_t)a->size);
    gw32(cells + 8, second);
    gw32(cells + 12, (uint32_t)b->size);
    const uint32_t args[] = {cells, cells + 8};
    uint32_t r = (uint32_t)cpu_call(function, args, 2);
    gfree(cells);
    return r;
}

static int own_compare(const DBT *a, const DBT *b) { return (int)two_items(current->compare, a, b); }
static size_t own_prefix(const DBT *a, const DBT *b) { return two_items(current->prefix, a, b); }

static u_int32_t own_hash(const void *data, size_t size)
{
    int inside = h_in_guest(data);
    uint32_t args[] = {inside ? h2g(data) : gmemdup(data, (uint32_t)size), (uint32_t)size};
    uint32_t r = (uint32_t)cpu_call(current->hash, args, 2);
    if (!inside) gfree(args[0]);
    return r;
}

static struct database *database_for(struct gcall *c)
{
    struct database *d = handle_host(gr32(A(c, 0) + G_DB_INTERNAL));
    current = d;
    return d;
}

static void answer(struct gcall *c, int result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
}

BRIDGE(b_dbopen)
{
    int type = (int)A(c, 3);
    uint32_t info = A(c, 4);
    struct database *d = calloc(1, sizeof(*d));
    union {
        BTREEINFO tree;
        HASHINFO hash;
        RECNOINFO records;
    } host;
    memset(&host, 0, sizeof(host));
    if (info && type == DB_BTREE) {
        d->compare = gr32(info + 20);
        d->prefix = gr32(info + 24);
        host.tree = (BTREEINFO){
            .flags = gr32(info), .cachesize = gr32(info + 4), .maxkeypage = (int)gr32(info + 8), .minkeypage = (int)gr32(info + 12),
            .psize = gr32(info + 16), .compare = d->compare ? own_compare : NULL, .prefix = d->prefix ? own_prefix : NULL, .lorder = (int)gr32(info + 28),
        };
    } else if (info && type == DB_HASH) {
        d->hash = gr32(info + 16);
        host.hash = (HASHINFO){
            .bsize = gr32(info), .ffactor = gr32(info + 4), .nelem = gr32(info + 8), .cachesize = gr32(info + 12),
            .hash = d->hash ? own_hash : NULL, .lorder = (int)gr32(info + 20),
        };
    } else if (info && type == DB_RECNO) {
        host.records = (RECNOINFO){
            .flags = gr32(info), .cachesize = gr32(info + 4), .psize = gr32(info + 8), .lorder = (int)gr32(info + 12),
            .reclen = gr32(info + 16), .bval = gr8(info + 20), .bfname = gp(gr32(info + 24)),
        };
    }
    current = d;
    d->host = dbopen(((int)A(c, 1) & O_CREAT ? s32_new_file : s32_system_file)(AS(c, 0)), (int)A(c, 1), (int)A(c, 2), (DBTYPE)type, info ? &host : NULL);
    if (!d->host) {
        guest_set_errno(errno);
        free(d);
        R32(c, 0);
        return;
    }
    static const char *const functions[] = {"_s32_db_close", "_s32_db_del", "_s32_db_get", "_s32_db_put", "_s32_db_seq", "_s32_db_sync"};
    uint32_t guest = gcalloc(1, G_DB_SIZE);
    gw32(guest, (uint32_t)d->host->type);
    for (uint32_t k = 0; k < 6; ++k) gw32(guest + 4 + 4 * k, bridge_lookup(functions[k]));
    gw32(guest + G_DB_INTERNAL, handle_for_opaque(d));
    gw32(guest + 32, bridge_lookup("_s32_db_fd"));
    R32(c, guest);
}

BRIDGE(b_db_close)
{
    struct database *d = database_for(c);
    int r = d->host->close(d->host);
    answer(c, r);
    handle_drop(gr32(A(c, 0) + G_DB_INTERNAL));
    if (d->key.guest) gfree(d->key.guest);
    if (d->data.guest) gfree(d->data.guest);
    free(d);
    gfree(A(c, 0));
}

BRIDGE(b_db_del)
{
    struct database *d = database_for(c);
    DBT key = item_in(A(c, 1));
    answer(c, d->host->del(d->host, &key, A(c, 2)));
}

BRIDGE(b_db_get)
{
    struct database *d = database_for(c);
    DBT key = item_in(A(c, 1)), data = {NULL, 0};
    int r = d->host->get(d->host, &key, &data, A(c, 3));
    answer(c, r);
    if (!r) item_out(A(c, 2), &d->data, &data);
}

BRIDGE(b_db_put)
{
    struct database *d = database_for(c);
    DBT key = item_in(A(c, 1)), data = item_in(A(c, 2)), before = key;
    int r = d->host->put(d->host, &key, &data, A(c, 3));
    answer(c, r);
    if (!r && (key.data != before.data || key.size != before.size)) item_out(A(c, 1), &d->key, &key);
}

BRIDGE(b_db_seq)
{
    struct database *d = database_for(c);
    DBT key = item_in(A(c, 1)), data = {NULL, 0};
    int r = d->host->seq(d->host, &key, &data, A(c, 3));
    answer(c, r);
    if (r) return;
    item_out(A(c, 1), &d->key, &key);
    item_out(A(c, 2), &d->data, &data);
}

BRIDGE(b_db_sync) { struct database *d = database_for(c); answer(c, d->host->sync(d->host, A(c, 1))); }
BRIDGE(b_db_fd) { struct database *d = database_for(c); answer(c, d->host->fd(d->host)); }

/* ndbm */

struct small_database {
    DBM *host;
    struct buffer key, data;
};

static struct small_database *small_for(struct gcall *c)
{
    current = NULL;
    return handle_host(A(c, 0));
}

static datum datum_in(struct gcall *c, int at) { return (datum){AP(c, at), A(c, at + 1)}; }

static void datum_out(struct gcall *c, struct buffer *b, datum d)
{
    R64(c, d.dptr ? kept(b, d.dptr, d.dsize) | (uint64_t)d.dsize << 32 : 0);
}

BRIDGE(b_dbm_open)
{
    DBM *host = dbm_open(AS(c, 0), (int)A(c, 1), (mode_t)A(c, 2));
    if (!host) {
        guest_set_errno(errno);
        R32(c, 0);
        return;
    }
    struct small_database *d = calloc(1, sizeof(*d));
    d->host = host;
    R32(c, handle_for_opaque(d));
}

BRIDGE(b_dbm_close)
{
    struct small_database *d = small_for(c);
    if (!d) return;
    dbm_close(d->host);
    handle_drop(A(c, 0));
    if (d->key.guest) gfree(d->key.guest);
    if (d->data.guest) gfree(d->data.guest);
    free(d);
}

BRIDGE(b_dbm_fetch) { struct small_database *d = small_for(c); datum_out(c, &d->data, dbm_fetch(d->host, datum_in(c, 1))); }
BRIDGE(b_dbm_firstkey) { struct small_database *d = small_for(c); datum_out(c, &d->key, dbm_firstkey(d->host)); }
BRIDGE(b_dbm_nextkey) { struct small_database *d = small_for(c); datum_out(c, &d->key, dbm_nextkey(d->host)); }
BRIDGE(b_dbm_store) { answer(c, dbm_store(small_for(c)->host, datum_in(c, 1), datum_in(c, 3), (int)A(c, 5))); }
BRIDGE(b_dbm_delete) { answer(c, dbm_delete(small_for(c)->host, datum_in(c, 1))); }
BRIDGE(b_dbm_error) { answer(c, dbm_error(small_for(c)->host)); }
BRIDGE(b_dbm_clearerr) { answer(c, dbm_clearerr(small_for(c)->host)); }
BRIDGE(b_dbm_dirfno) { answer(c, dbm_dirfno(small_for(c)->host)); }

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
#define P(name) BFN("_s32_" #name, b_##name)
    D(dbopen), P(db_close), P(db_del), P(db_get), P(db_put), P(db_seq), P(db_sync), P(db_fd),
    D(dbm_open), D(dbm_close), D(dbm_fetch), D(dbm_firstkey), D(dbm_nextkey), D(dbm_store), D(dbm_delete), D(dbm_error), D(dbm_clearerr),
    D(dbm_dirfno),
};

void bridge_databases_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
