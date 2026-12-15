/*
 * Registry system calls (SYS_REG_OPEN .. SYS_REG_KEY_NAME, see infsys.h).
 *
 * An open key is a KO_REGKEY kernel object in the process handle table, so
 * it is closed with the process like any other handle. Data crosses the
 * user boundary through kernel buffers only: nothing touches user memory
 * while the registry lock is held, so a bad pointer or a page-in never
 * stalls other registry users.
 */
#include "regint.h"
#include "proc.h"
#include "infsys.h"

#define ARG(i) (a[i])
#define E(x) ((u32)-(x))
#define ERROR_NOACCESS 998
#define IS_PREDEF(h) ((h) >= HKEY_CLASSES_ROOT_V && (h) <= HKEY_DYN_DATA_V)

static void rh_destroy(struct kobj *o)
{
    struct reg_handle *h = o->data;
    REG_LOCK();
    reg_detach_notifies(h);
    if (h->key)
        key_unref(h->key);
    h->key = NULL;
    REG_UNLOCK();
}

/* caller holds reg_lock; *ho (if set) must be released with kobj_unref */
static int get_key(u32 hkey, struct reg_key **out, struct kobj **ho, struct reg_handle **rh)
{
    *ho = NULL;
    if (rh)
        *rh = NULL;
    if (IS_PREDEF(hkey)) {
        int err = -ERROR_INVALID_HANDLE;
        struct reg_key *k = reg_root_for(hkey, &err);
        if (!k)
            return err;
        *out = k;
        return 0;
    }
    struct kobj *o = handle_get(current->proc, hkey, KO_REGKEY);
    if (!o)
        return -ERROR_INVALID_HANDLE;
    struct reg_handle *h = o->data;
    if (!h->key) {
        kobj_unref(o);
        return -ERROR_INVALID_HANDLE;
    }
    if (h->key->flags & RK_DELETED) {
        kobj_unref(o);
        return -ERROR_KEY_DELETED;
    }
    *out = h->key;
    *ho = o;
    if (rh)
        *rh = h;
    return 0;
}

/* caller holds reg_lock */
static int new_handle(struct reg_key *k, u32 access, u32 *out)
{
    struct kobj *o = kobj_new(KO_REGKEY, sizeof(struct reg_handle));
    if (!o)
        return -ERROR_NOT_ENOUGH_MEMORY;
    struct reg_handle *h = o->data;
    h->key = k;
    h->access = access;
    list_init(&h->notifies);
    key_ref(k);
    o->destroy = rh_destroy;
    u32 hv = handle_alloc(current->proc, o, access);
    if (!hv) {
        kobj_unref(o);
        return -ERROR_TOO_MANY_OPEN_FILES;
    }
    *out = hv;
    return 0;
}

/* a user string of at most max characters; NULL reads as "" */
static int ustr(u32 p, char *buf, u32 max)
{
    buf[0] = 0;
    if (!p)
        return 0;
    if (strncpy_from_user(buf, p, max + 2) < 0)
        return -ERROR_NOACCESS;
    u32 l = strlen(buf);
    if (l > max)
        return -ERROR_INVALID_PARAMETER;
    return (int)l;
}

static int user_file(u32 up, char *out)
{
    char tmp[MAX_PATH];
    if (!up || strncpy_from_user(tmp, up, sizeof tmp) < 0 || !tmp[0])
        return -ERROR_INVALID_PARAMETER;
    struct process *p = current->proc;
    return vfs_normalize(tmp, p->curdir[0] ? p->curdir : "C:\\", out);
}

static int put_u32(u32 addr, u32 v)
{
    if (!addr)
        return 0;
    return copy_to_user(addr, &v, 4) < 0 ? -ERROR_NOACCESS : 0;
}

/* ------------------------------------------------------------------ calls */
static int do_open(u32 *a)
{
    char path[REG_MAX_PATH + 2];
    int r = ustr(ARG(1), path, REG_MAX_PATH);
    if (r < 0)
        return r;
    if (!ARG(3))
        return -ERROR_INVALID_PARAMETER;
    struct reg_key *base, *k = NULL;
    struct kobj *ho;
    u32 disp = 2, hv = 0;
    REG_LOCK();
    r = get_key(ARG(0), &base, &ho, NULL);
    if (r == 0) {
        if (ARG(2) & INF_REG_CREATE)
            r = key_create(base, path, (ARG(2) & INF_REG_VOLATILE) ? RK_VOLATILE : 0, &k, &disp);
        else
            r = key_lookup(base, path, &k);
        if (r == 0)
            r = new_handle(k, ARG(5), &hv);
    }
    REG_UNLOCK();
    kobj_unref(ho);
    if (r < 0)
        return r;
    if (put_u32(ARG(3), hv) < 0) {
        handle_close(current->proc, hv);
        return -ERROR_NOACCESS;
    }
    put_u32(ARG(4), disp);
    return 0;
}

static int do_query(u32 *a)
{
    char name[REG_MAX_VALUE_NAME + 2];
    int r = ustr(ARG(1), name, REG_MAX_VALUE_NAME);
    if (r < 0)
        return r;
    u32 cap = 0;
    if (ARG(4) && copy_from_user(&cap, ARG(4), 4) < 0)
        return -ERROR_NOACCESS;
    if (ARG(3) && !ARG(4))
        return -ERROR_INVALID_PARAMETER;
    struct reg_key *k;
    struct kobj *ho;
    u32 type = 0, size = 0;
    u8 *copy = NULL;
    REG_LOCK();
    r = get_key(ARG(0), &k, &ho, NULL);
    if (r == 0) {
        reg_refresh(k);
        struct reg_value *v = key_value(k, name);
        if (!v)
            r = -ERROR_FILE_NOT_FOUND;
        else {
            type = v->type;
            size = v->size;
            if (ARG(3)) {
                if (size > cap)
                    r = -ERROR_MORE_DATA;
                else if (size) {
                    copy = kmalloc(size);
                    if (copy)
                        memcpy(copy, v->data, size);
                    else
                        r = -ERROR_NOT_ENOUGH_MEMORY;
                }
            }
        }
    }
    REG_UNLOCK();
    kobj_unref(ho);
    if (r == 0 || r == -ERROR_MORE_DATA) {
        if (put_u32(ARG(2), type) < 0 || put_u32(ARG(4), size) < 0)
            r = -ERROR_NOACCESS;
        else if (copy && copy_to_user(ARG(3), copy, size) < 0)
            r = -ERROR_NOACCESS;
    }
    kfree(copy);
    return r;
}

static int do_set(u32 *a)
{
    char name[REG_MAX_VALUE_NAME + 2];
    int r = ustr(ARG(1), name, REG_MAX_VALUE_NAME);
    if (r < 0)
        return r;
    u32 size = ARG(4);
    if (size > REG_MAX_DATA)
        return -ERROR_INVALID_PARAMETER;
    u8 *data = NULL;
    if (size) {
        if (!ARG(3))
            return -ERROR_NOACCESS;
        data = kmalloc(size);
        if (!data)
            return -ERROR_NOT_ENOUGH_MEMORY;
        if (copy_from_user(data, ARG(3), size) < 0) {
            kfree(data);
            return -ERROR_NOACCESS;
        }
    }
    struct reg_key *k;
    struct kobj *ho;
    REG_LOCK();
    r = get_key(ARG(0), &k, &ho, NULL);
    if (r == 0)
        r = key_set_value(k, name, ARG(2), data, size);
    REG_UNLOCK();
    kobj_unref(ho);
    kfree(data);
    return r;
}

static int do_delete_value(u32 *a)
{
    char name[REG_MAX_VALUE_NAME + 2];
    int r = ustr(ARG(1), name, REG_MAX_VALUE_NAME);
    if (r < 0)
        return r;
    struct reg_key *k;
    struct kobj *ho;
    REG_LOCK();
    r = get_key(ARG(0), &k, &ho, NULL);
    if (r == 0)
        r = key_delete_value(k, name);
    REG_UNLOCK();
    kobj_unref(ho);
    return r;
}

static int do_delete_key(u32 *a)
{
    char path[REG_MAX_PATH + 2];
    int r = ustr(ARG(1), path, REG_MAX_PATH);
    if (r < 0)
        return r;
    bool self = true;
    for (const char *p = path; *p; p++)
        if (*p != '\\')
            self = false;
    if (self && IS_PREDEF(ARG(0)))
        return -ERROR_ACCESS_DENIED;
    struct reg_key *base, *k;
    struct kobj *ho;
    REG_LOCK();
    r = get_key(ARG(0), &base, &ho, NULL);
    if (r == 0)
        r = key_lookup(base, path, &k);
    if (r == 0)
        r = key_delete_tree(k);
    REG_UNLOCK();
    kobj_unref(ho);
    return r;
}

static int do_enum_key(u32 *a)
{
    char name[REG_MAX_KEY_NAME + 1];
    u64 lw = 0;
    u32 len = 0;
    struct reg_key *k;
    struct kobj *ho;
    REG_LOCK();
    int r = get_key(ARG(0), &k, &ho, NULL);
    if (r == 0) {
        reg_refresh(k);
        if (ARG(1) >= k->nkids)
            r = -ERROR_NO_MORE_ITEMS;
        else {
            struct reg_key *c = k->kids[ARG(1)];
            strlcpy(name, c->name, sizeof name);
            len = strlen(name);
            lw = c->last_write;
        }
    }
    REG_UNLOCK();
    kobj_unref(ho);
    if (r < 0)
        return r;
    if (put_u32(ARG(4), len) < 0)
        return -ERROR_NOACCESS;
    if (ARG(5) && copy_to_user(ARG(5), &lw, 8) < 0)
        return -ERROR_NOACCESS;
    if (!ARG(2) || len + 1 > ARG(3))
        return -ERROR_MORE_DATA;
    if (copy_to_user(ARG(2), name, len + 1) < 0)
        return -ERROR_NOACCESS;
    return 0;
}

static int do_enum_value(u32 *a)
{
    u32 namecap = 0, datacap = 0;
    if (ARG(3) && copy_from_user(&namecap, ARG(3), 4) < 0)
        return -ERROR_NOACCESS;
    if (ARG(6) && copy_from_user(&datacap, ARG(6), 4) < 0)
        return -ERROR_NOACCESS;
    if (ARG(5) && !ARG(6))
        return -ERROR_INVALID_PARAMETER;
    char name[REG_MAX_VALUE_NAME + 1];
    u32 type = 0, size = 0, nl = 0;
    u8 *copy = NULL;
    struct reg_key *k;
    struct kobj *ho;
    REG_LOCK();
    int r = get_key(ARG(0), &k, &ho, NULL);
    if (r == 0) {
        reg_refresh(k);
        if (ARG(1) >= k->nvals)
            r = -ERROR_NO_MORE_ITEMS;
        else {
            struct reg_value *v = k->vals[ARG(1)];
            strlcpy(name, v->name, sizeof name);
            nl = strlen(name);
            type = v->type;
            size = v->size;
            if (ARG(5) && size && size <= datacap) {
                copy = kmalloc(size);
                if (copy)
                    memcpy(copy, v->data, size);
                else
                    r = -ERROR_NOT_ENOUGH_MEMORY;
            }
        }
    }
    REG_UNLOCK();
    kobj_unref(ho);
    if (r < 0) {
        kfree(copy);
        return r;
    }
    if (ARG(2)) {
        if (nl + 1 > namecap)
            r = -ERROR_MORE_DATA;
        else if (copy_to_user(ARG(2), name, nl + 1) < 0)
            r = -ERROR_NOACCESS;
    }
    if (r == 0 && ARG(5)) {
        if (size > datacap)
            r = -ERROR_MORE_DATA;
        else if (copy && copy_to_user(ARG(5), copy, size) < 0)
            r = -ERROR_NOACCESS;
    }
    kfree(copy);
    if (r == -ERROR_NOACCESS)
        return r;
    if (put_u32(ARG(3), nl) < 0 || put_u32(ARG(4), type) < 0 || put_u32(ARG(6), size) < 0)
        return -ERROR_NOACCESS;
    return r;
}

static int do_info(u32 *a)
{
    struct inf_reginfo ri;
    memset(&ri, 0, sizeof ri);
    struct reg_key *k;
    struct kobj *ho;
    REG_LOCK();
    int r = get_key(ARG(0), &k, &ho, NULL);
    if (r == 0) {
        reg_refresh(k);
        ri.subkeys = k->nkids;
        for (u32 i = 0; i < k->nkids; i++)
            ri.max_subkey_len = MAX(ri.max_subkey_len, (u32)strlen(k->kids[i]->name));
        ri.values = k->nvals;
        for (u32 i = 0; i < k->nvals; i++) {
            ri.max_value_name_len = MAX(ri.max_value_name_len, (u32)strlen(k->vals[i]->name));
            ri.max_value_len = MAX(ri.max_value_len, k->vals[i]->size);
        }
        ri.last_write_lo = (u32)k->last_write;
        ri.last_write_hi = (u32)(k->last_write >> 32);
        ri.flags = ((k->flags & RK_VOLATILE) ? 1 : 0) | ((k->flags & RK_HIVE_ROOT) ? 2 : 0);
    }
    REG_UNLOCK();
    kobj_unref(ho);
    if (r < 0)
        return r;
    return copy_to_user(ARG(1), &ri, sizeof ri) < 0 ? -ERROR_NOACCESS : 0;
}

static int do_notify(u32 *a)
{
    struct kobj *ev = handle_get(current->proc, ARG(1), KO_EVENT);
    if (!ev)
        return -ERROR_INVALID_HANDLE;
    struct reg_key *k;
    struct kobj *ho;
    struct reg_handle *rh;
    REG_LOCK();
    int r = get_key(ARG(0), &k, &ho, &rh);
    if (r == 0)
        r = reg_add_notify(k, rh, ev, ARG(2) != 0, ARG(3));
    REG_UNLOCK();
    kobj_unref(ho);
    kobj_unref(ev);
    return r;
}

/* pins the key named by hkey (plus an optional subkey) across unlocked work */
static int pin_key(u32 hkey, const char *sub, struct reg_key **out)
{
    struct reg_key *base, *k;
    struct kobj *ho;
    REG_LOCK();
    int r = get_key(hkey, &base, &ho, NULL);
    if (r == 0)
        r = key_lookup(base, sub, &k);
    if (r == 0) {
        key_ref(k);
        *out = k;
    }
    REG_UNLOCK();
    kobj_unref(ho);
    return r;
}

static void unpin_key(struct reg_key *k)
{
    REG_LOCK();
    key_unref(k);
    REG_UNLOCK();
}

static int do_save(u32 *a)
{
    char path[MAX_PATH];
    int r = user_file(ARG(1), path);
    if (r < 0)
        return r;
    struct reg_key *k;
    r = pin_key(ARG(0), "", &k);
    if (r < 0)
        return r;
    r = hive_save_file(k, path, true);
    unpin_key(k);
    klog(LOG_APP, "registry: %s saved a key to %s (%d)", current->proc->name, path, r);
    return r;
}

/* restore the file's tree into k (pinned) */
static int restore_into(struct reg_key *k, const char *path, u32 flags)
{
    struct reg_key *root;
    int r = hive_load_file(path, NULL, &root);
    if (r < 0)
        return r;
    REG_LOCK();
    if (k->flags & RK_DELETED)
        r = -ERROR_KEY_DELETED;
    else {
        key_clear(k);
        key_graft(k, root);
        root = NULL;
        if (flags & 1) {        /* REG_WHOLE_HIVE_VOLATILE */
            for (u32 i = 0; i < k->nkids; i++)
                k->kids[i]->flags |= RK_VOLATILE;
        }
        key_touch(k, RN_NAME | RN_LAST_SET);
    }
    REG_UNLOCK();
    if (root)
        key_destroy_detached(root);
    return r;
}

static int do_restore(u32 *a)
{
    char path[MAX_PATH];
    int r = user_file(ARG(1), path);
    if (r < 0)
        return r;
    struct reg_key *k;
    r = pin_key(ARG(0), "", &k);
    if (r < 0)
        return r;
    r = restore_into(k, path, ARG(2));
    unpin_key(k);
    return r;
}

static int do_replace(u32 *a)
{
    char sub[REG_MAX_PATH + 2], nf[MAX_PATH], of[MAX_PATH];
    int r = ustr(ARG(1), sub, REG_MAX_PATH);
    if (r < 0 || (r = user_file(ARG(2), nf)) < 0 || (r = user_file(ARG(3), of)) < 0)
        return r;
    struct reg_key *k;
    r = pin_key(ARG(0), sub, &k);
    if (r < 0)
        return r;
    /* make sure the new file is usable before touching anything */
    struct reg_key *probe;
    r = hive_load_file(nf, NULL, &probe);
    if (r == 0) {
        key_destroy_detached(probe);
        r = hive_save_file(k, of, false);
        if (r == 0)
            r = restore_into(k, nf, 0);
    }
    unpin_key(k);
    return r;
}

static int do_load(u32 *a)
{
    if (ARG(0) != HKEY_LOCAL_MACHINE_V && ARG(0) != HKEY_USERS_V)
        return -ERROR_INVALID_PARAMETER;
    char sub[REG_MAX_KEY_NAME + 2], path[MAX_PATH];
    int r = ustr(ARG(1), sub, REG_MAX_KEY_NAME);
    if (r <= 0 || strchr(sub, '\\'))
        return r < 0 ? r : -ERROR_INVALID_PARAMETER;
    if ((r = user_file(ARG(2), path)) < 0)
        return r;
    struct hive *h = kzalloc(sizeof *h);
    if (!h)
        return -ERROR_NOT_ENOUGH_MEMORY;
    strlcpy(h->label, sub, sizeof h->label);
    strlcpy(h->base, path, sizeof h->base);
    h->main = false;
    reg_save_lock();
    struct reg_key *root;
    r = hive_load_file(path, h, &root);
    if (r < 0) {
        reg_save_unlock();
        kfree(h);
        return r == -ERROR_FILE_NOT_FOUND || r == -ERROR_PATH_NOT_FOUND ? r : -ERROR_BADDB;
    }
    REG_LOCK();
    struct reg_key *parent = ARG(0) == HKEY_LOCAL_MACHINE_V ? reg_hklm : reg_hku;
    char *nm = kstrdup(sub);
    if (key_child(parent, sub, strlen(sub)))
        r = -ERROR_ALREADY_EXISTS;
    else if (!nm || key_add_child(parent, root) < 0)
        r = -ERROR_NOT_ENOUGH_MEMORY;
    if (r == 0) {
        kfree(root->name);
        root->name = nm;
        nm = NULL;
        root->flags |= RK_HIVE_ROOT;
        h->root = root;
        h->persistent = true;
        snprintf(h->source, sizeof h->source, "%s (loaded)", path);
        list_add_tail(&reg_hives, &h->link);
        key_touch(parent, RN_NAME);
    }
    REG_UNLOCK();
    reg_save_unlock();
    kfree(nm);
    if (r < 0) {
        key_destroy_detached(root);
        kfree(h);
    } else {
        klog(LOG_APP, "registry: %s loaded %s as %s\\%s", current->proc->name, path, parent->name, sub);
    }
    return r;
}

static int do_unload(u32 *a)
{
    if (ARG(0) != HKEY_LOCAL_MACHINE_V && ARG(0) != HKEY_USERS_V)
        return -ERROR_INVALID_PARAMETER;
    char sub[REG_MAX_KEY_NAME + 2];
    int r = ustr(ARG(1), sub, REG_MAX_KEY_NAME);
    if (r <= 0)
        return r < 0 ? r : -ERROR_INVALID_PARAMETER;
    struct reg_key *parent = ARG(0) == HKEY_LOCAL_MACHINE_V ? reg_hklm : reg_hku;
    reg_save_lock();
    REG_LOCK();
    struct reg_key *k = key_child(parent, sub, strlen(sub));
    struct hive *h = k ? k->hive : NULL;
    if (!k)
        r = -ERROR_FILE_NOT_FOUND;
    else if (!(k->flags & RK_HIVE_ROOT) || !h || h->main || h->root != k)
        r = -ERROR_INVALID_PARAMETER;
    REG_UNLOCK();
    if (r >= 0) {
        r = hive_save(h);
        REG_LOCK();
        k->flags &= ~RK_HIVE_ROOT;
        key_set_hive(k, NULL);
        key_delete_tree(k);
        list_del(&h->link);
        REG_UNLOCK();
        kfree(h);
    }
    reg_save_unlock();
    return r;
}

static int do_key_name(u32 *a)
{
    char *buf = kmalloc(REG_MAX_PATH + 300);
    if (!buf)
        return -ERROR_NOT_ENOUGH_MEMORY;
    struct reg_key *k;
    struct kobj *ho;
    REG_LOCK();
    int r = get_key(ARG(0), &k, &ho, NULL);
    if (r == 0)
        r = key_full_path(k, buf, REG_MAX_PATH + 300);
    REG_UNLOCK();
    kobj_unref(ho);
    if (r >= 0) {
        u32 len = r;
        if (!ARG(1) || len + 1 > ARG(2))
            r = -ERROR_MORE_DATA;
        else if (copy_to_user(ARG(1), buf, len + 1) < 0)
            r = -ERROR_NOACCESS;
    }
    kfree(buf);
    return r;
}

u32 sys_registry(u32 n, u32 *a)
{
    if (!reg_ready)
        reg_init_memory();
    int r;
    switch (n) {
    case SYS_REG_OPEN: r = do_open(a); break;
    case SYS_REG_CLOSE:
        r = IS_PREDEF(ARG(0)) ? 0 : handle_close(current->proc, ARG(0));
        break;
    case SYS_REG_QUERY: r = do_query(a); break;
    case SYS_REG_SET: r = do_set(a); break;
    case SYS_REG_DELETE_VALUE: r = do_delete_value(a); break;
    case SYS_REG_DELETE_KEY: r = do_delete_key(a); break;
    case SYS_REG_ENUM_KEY: r = do_enum_key(a); break;
    case SYS_REG_ENUM_VALUE: r = do_enum_value(a); break;
    case SYS_REG_FLUSH: r = registry_flush_all(); break;
    case SYS_REG_INFO: r = do_info(a); break;
    case SYS_REG_NOTIFY: r = do_notify(a); break;
    case SYS_REG_SAVE: r = do_save(a); break;
    case SYS_REG_LOAD: r = do_load(a); break;
    case SYS_REG_UNLOAD: r = do_unload(a); break;
    case SYS_REG_RESTORE: r = do_restore(a); break;
    case SYS_REG_REPLACE: r = do_replace(a); break;
    case SYS_REG_KEY_NAME: r = do_key_name(a); break;
    default: r = -ERROR_INVALID_FUNCTION; break;
    }
    return (u32)r;
}
