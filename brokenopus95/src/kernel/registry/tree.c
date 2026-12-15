/*
 * Registry tree: keys, values, paths, deletion and change notification.
 *
 * The whole registry is one in-memory tree guarded by reg_lock. Keys keep
 * their subkeys and values in creation order, so an index passed to the
 * enumeration calls always names the same entry until something is added or
 * removed. Names compare without regard to case and keep the case they were
 * created with.
 *
 * A key that is deleted while handles are open on it is detached from the
 * tree and flagged deleted; it lives until its last handle closes and every
 * operation on it fails with ERROR_KEY_DELETED. All tree walks are
 * iterative so a deep tree can never overrun a 16 KB kernel stack.
 */
#include "regint.h"

struct kmutex_simple reg_lock;
struct reg_key *reg_hklm, *reg_hku, *reg_dyn;
struct hive hive_system, hive_user, hive_dyn;
struct list reg_hives = LIST_INIT(reg_hives);
bool reg_ready;

u64 reg_now(void)
{
    /* FILETIME: 100 ns units since 1 January 1601 */
    u64 ms = time_ms();
    u64 frac;
    udiv64(ms, 1000, &frac);
    return (time_unix() + 11644473600ULL) * 10000000ULL + frac * 10000ULL;
}

bool reg_name_ok(const char *s, u32 n, u32 max)
{
    if (n > max)
        return false;
    for (u32 i = 0; i < n; i++)
        if ((u8)s[i] < 0x20)
            return false;
    return true;
}

struct reg_key *key_new(const char *name, u32 nlen, struct hive *h, u32 flags)
{
    struct reg_key *k = kzalloc(sizeof *k);
    if (!k)
        return NULL;
    k->name = kmalloc(nlen + 1);
    if (!k->name) {
        kfree(k);
        return NULL;
    }
    memcpy(k->name, name, nlen);
    k->name[nlen] = 0;
    k->hive = h;
    k->flags = flags;
    k->last_write = reg_now();
    list_init(&k->notifies);
    return k;
}

static void value_free(struct reg_value *v)
{
    if (!v)
        return;
    kfree(v->name);
    kfree(v->data);
    kfree(v);
}

static void key_drop_values(struct reg_key *k)
{
    for (u32 i = 0; i < k->nvals; i++)
        value_free(k->vals[i]);
    kfree(k->vals);
    k->vals = NULL;
    k->nvals = k->capvals = 0;
}

void key_free(struct reg_key *k)
{
    key_drop_values(k);
    kfree(k->kids);
    kfree(k->name);
    kfree(k);
}

void key_ref(struct reg_key *k)
{
    k->refs++;
}

void key_unref(struct reg_key *k)
{
    if (!k)
        return;
    if (k->refs)
        k->refs--;
    if (!k->refs && (k->flags & RK_DELETED))
        key_free(k);
}

/* ------------------------------------------------------------------ notifications */
static void notify_drop(struct reg_notify *n, bool signal)
{
    list_del(&n->klink);
    list_del(&n->hlink);
    if (!n->owner && n->key->refs)
        n->key->refs--;         /* never frees here: callers own the key's lifetime */
    if (signal)
        event_set(n->event);
    kobj_unref(n->event);
    kfree(n);
}

static void notify_fire(struct reg_key *k, u32 what)
{
    for (struct reg_key *a = k; a; a = a->parent) {
        struct list *it, *tmp;
        list_for_each_safe(it, tmp, &a->notifies) {
            struct reg_notify *n = container_of(it, struct reg_notify, klink);
            if ((n->filter & what) && (a == k || n->subtree))
                notify_drop(n, true);
        }
    }
}

/* h may be NULL for a predefined key: the record then pins the key itself
 * and lives until it fires or the key is deleted */
int reg_add_notify(struct reg_key *k, struct reg_handle *h, struct kobj *event, bool subtree, u32 filter)
{
    struct reg_notify *n = kzalloc(sizeof *n);
    if (!n)
        return -ERROR_NOT_ENOUGH_MEMORY;
    kobj_ref(event);
    n->event = event;
    n->owner = h;
    n->key = k;
    n->filter = filter ? filter : (RN_NAME | RN_ATTRIBUTES | RN_LAST_SET | RN_SECURITY);
    n->subtree = subtree;
    list_add_tail(&k->notifies, &n->klink);
    if (h)
        list_add_tail(&h->notifies, &n->hlink);
    else {
        list_init(&n->hlink);
        k->refs++;
    }
    return 0;
}

/* the handle is closing: Windows signals any notification still pending */
void reg_detach_notifies(struct reg_handle *h)
{
    struct list *it, *tmp;
    list_for_each_safe(it, tmp, &h->notifies) {
        struct reg_notify *n = container_of(it, struct reg_notify, hlink);
        notify_drop(n, true);
    }
}

/* ------------------------------------------------------------------ dirty tracking */
bool key_persistent(struct reg_key *k)
{
    return !(k->flags & (RK_VOLATILE | RK_DELETED)) && k->hive && k->hive->persistent;
}

void hive_mark_dirty(struct hive *h)
{
    if (!h || !h->persistent)
        return;
    if (!h->dirty) {
        h->first_dirty = ticks;
        h->dirty = true;
    }
    h->last_change = ticks;
    reg_wake_flusher();
}

void key_touch(struct reg_key *k, u32 what)
{
    k->last_write = reg_now();
    if (key_persistent(k))
        hive_mark_dirty(k->hive);
    notify_fire(k, what);
}

/* a subkey of k appeared or went away: the hive only changes if the subkey is stored */
static void key_touch_child(struct reg_key *k, struct reg_key *child)
{
    k->last_write = reg_now();
    if (key_persistent(k) && !(child->flags & RK_VOLATILE) && child->hive == k->hive)
        hive_mark_dirty(k->hive);
    notify_fire(k, RN_NAME);
}

/* ------------------------------------------------------------------ children */
int key_add_child(struct reg_key *parent, struct reg_key *kid)
{
    if (parent->nkids == parent->capkids) {
        u32 nc = parent->capkids ? parent->capkids * 2 : 4;
        struct reg_key **na = kmalloc(nc * sizeof *na);
        if (!na)
            return -ERROR_NOT_ENOUGH_MEMORY;
        if (parent->nkids)
            memcpy(na, parent->kids, parent->nkids * sizeof *na);
        kfree(parent->kids);
        parent->kids = na;
        parent->capkids = nc;
    }
    parent->kids[parent->nkids++] = kid;
    kid->parent = parent;
    return 0;
}

static void key_remove_child(struct reg_key *parent, struct reg_key *kid)
{
    for (u32 i = 0; i < parent->nkids; i++) {
        if (parent->kids[i] == kid) {
            memmove(&parent->kids[i], &parent->kids[i + 1], (parent->nkids - i - 1) * sizeof(struct reg_key *));
            parent->nkids--;
            return;
        }
    }
}

struct reg_key *key_child(struct reg_key *k, const char *name, u32 nlen)
{
    for (u32 i = 0; i < k->nkids; i++) {
        struct reg_key *c = k->kids[i];
        if (!strnicmp(c->name, name, nlen) && c->name[nlen] == 0)
            return c;
    }
    return NULL;
}

static u32 key_depth(struct reg_key *k)
{
    u32 d = 0;
    for (; k->parent; k = k->parent)
        d++;
    return d;
}

/* ------------------------------------------------------------------ paths */
int key_lookup(struct reg_key *base, const char *path, struct reg_key **out)
{
    struct reg_key *k = base;
    if (k->flags & RK_DELETED)
        return -ERROR_KEY_DELETED;
    const char *p = path ? path : "";
    while (*p) {
        while (*p == '\\')
            p++;
        if (!*p)
            break;
        const char *s = p;
        while (*p && *p != '\\')
            p++;
        k = key_child(k, s, p - s);
        if (!k)
            return -ERROR_FILE_NOT_FOUND;
    }
    *out = k;
    return 0;
}

int key_create(struct reg_key *base, const char *path, u32 flags, struct reg_key **out, u32 *disposition)
{
    struct reg_key *k = base;
    bool created = false;
    if (k->flags & RK_DELETED)
        return -ERROR_KEY_DELETED;
    const char *p = path ? path : "";
    u32 depth = key_depth(k);
    while (*p) {
        while (*p == '\\')
            p++;
        if (!*p)
            break;
        const char *s = p;
        while (*p && *p != '\\')
            p++;
        u32 n = p - s;
        struct reg_key *c = key_child(k, s, n);
        if (!c) {
            if (!reg_name_ok(s, n, REG_MAX_KEY_NAME))
                return -ERROR_INVALID_PARAMETER;
            if (depth + 1 > REG_MAX_DEPTH)
                return -ERROR_INVALID_PARAMETER;
            u32 f = flags & RK_VOLATILE;
            if (k->hive == &hive_dyn)
                f |= RK_VOLATILE;
            if ((k->flags & RK_VOLATILE) && !(f & RK_VOLATILE))
                return -ERROR_CHILD_MUST_BE_VOLATILE;
            c = key_new(s, n, k->hive, f);
            if (!c)
                return -ERROR_NOT_ENOUGH_MEMORY;
            if (key_add_child(k, c) < 0) {
                key_free(c);
                return -ERROR_NOT_ENOUGH_MEMORY;
            }
            key_touch_child(k, c);
            created = true;
        } else {
            created = false;
        }
        k = c;
        depth++;
    }
    *out = k;
    if (disposition)
        *disposition = created ? 1 : 2;     /* REG_CREATED_NEW_KEY / REG_OPENED_EXISTING_KEY */
    return 0;
}

/* Detach a subtree that is no longer reachable and destroy it bottom up.
 * Uses the child arrays themselves as the traversal stack. */
static void destroy_subtree(struct reg_key *top)
{
    struct reg_key *n = top;
    top->parent = NULL;
    while (n) {
        if (n->nkids) {
            n = n->kids[--n->nkids];
            continue;
        }
        struct reg_key *up = n == top ? NULL : n->parent;
        n->flags |= RK_DELETED;
        struct list *it, *tmp;
        list_for_each_safe(it, tmp, &n->notifies) {
            struct reg_notify *r = container_of(it, struct reg_notify, klink);
            notify_drop(r, true);
        }
        key_drop_values(n);
        kfree(n->kids);
        n->kids = NULL;
        n->capkids = 0;
        n->parent = NULL;
        if (!n->refs)
            key_free(n);
        n = up;
    }
}

int key_delete_tree(struct reg_key *k)
{
    if (k->flags & RK_DELETED)
        return -ERROR_KEY_DELETED;
    if (k->flags & (RK_ROOT | RK_HIVE_ROOT) || !k->parent)
        return -ERROR_ACCESS_DENIED;
    struct reg_key *parent = k->parent;
    key_remove_child(parent, k);
    key_touch_child(parent, k);
    destroy_subtree(k);
    return 0;
}

void key_destroy_detached(struct reg_key *k)
{
    if (k)
        destroy_subtree(k);
}

void key_clear(struct reg_key *k)
{
    key_drop_values(k);
    while (k->nkids) {
        struct reg_key *c = k->kids[--k->nkids];
        destroy_subtree(c);
    }
    key_touch(k, RN_NAME | RN_LAST_SET);
}

/* iterative preorder walk: pre() may return 1 to skip a key's children, a
 * negative error to stop */
struct walk_frame { struct reg_key *k; u32 i; };
int key_walk(struct reg_key *root, int (*pre)(struct reg_key *, void *, int), int (*post)(struct reg_key *, void *, int),
             void *ctx)
{
    struct walk_frame *st = kmalloc(sizeof *st * (REG_MAX_DEPTH + 2));
    if (!st)
        return -ERROR_NOT_ENOUGH_MEMORY;
    int sp = 0, r = 0;
    if (pre) {
        r = pre(root, ctx, 0);
        if (r < 0)
            goto out;
        if (r == 1) {
            r = 0;
            goto out;
        }
    }
    st[0].k = root;
    st[0].i = 0;
    while (sp >= 0) {
        struct walk_frame *f = &st[sp];
        if (f->i < f->k->nkids) {
            struct reg_key *c = f->k->kids[f->i++];
            if (sp + 1 > REG_MAX_DEPTH)
                continue;
            if (pre) {
                r = pre(c, ctx, sp + 1);
                if (r < 0)
                    goto out;
                if (r == 1) {
                    r = 0;
                    continue;
                }
            }
            sp++;
            st[sp].k = c;
            st[sp].i = 0;
        } else {
            if (post) {
                r = post(f->k, ctx, sp);
                if (r < 0)
                    goto out;
            }
            sp--;
        }
    }
    r = 0;
out:
    kfree(st);
    return r;
}

static int set_hive_cb(struct reg_key *k, void *ctx, int depth)
{
    k->hive = ctx;
    return 0;
}

void key_set_hive(struct reg_key *k, struct hive *h)
{
    key_walk(k, set_hive_cb, NULL, h);
}

int key_full_path(struct reg_key *k, char *out, u32 n)
{
    const char *parts[REG_MAX_DEPTH + 1];
    int np = 0;
    for (struct reg_key *a = k; a && np <= REG_MAX_DEPTH; a = a->parent)
        parts[np++] = a->name;
    u32 len = 0;
    if (n)
        out[0] = 0;
    for (int i = np - 1; i >= 0; i--) {
        u32 l = strlen(parts[i]);
        if (len + l + 2 > n)
            return -ERROR_MORE_DATA;
        memcpy(out + len, parts[i], l);
        len += l;
        if (i)
            out[len++] = '\\';
        out[len] = 0;
    }
    return (int)len;
}

/* ------------------------------------------------------------------ values */
struct reg_value *key_value(struct reg_key *k, const char *name)
{
    if (!name)
        name = "";
    for (u32 i = 0; i < k->nvals; i++)
        if (!stricmp(k->vals[i]->name, name))
            return k->vals[i];
    return NULL;
}

int key_set_value(struct reg_key *k, const char *name, u32 type, const void *data, u32 size)
{
    if (k->flags & RK_DELETED)
        return -ERROR_KEY_DELETED;
    if (!name)
        name = "";
    u32 nl = strlen(name);
    if (!reg_name_ok(name, nl, REG_MAX_VALUE_NAME) || size > REG_MAX_DATA)
        return -ERROR_INVALID_PARAMETER;
    struct reg_value *v = key_value(k, name);
    if (v && v->type == type && v->size == size && (!size || !memcmp(v->data, data, size)))
        return 0;   /* unchanged: nothing to write back */
    u8 *copy = NULL;
    if (size) {
        copy = kmalloc(size);
        if (!copy)
            return -ERROR_NOT_ENOUGH_MEMORY;
        memcpy(copy, data, size);
    }
    if (!v) {
        if (k->nvals == k->capvals) {
            u32 nc = k->capvals ? k->capvals * 2 : 4;
            struct reg_value **na = kmalloc(nc * sizeof *na);
            if (!na) {
                kfree(copy);
                return -ERROR_NOT_ENOUGH_MEMORY;
            }
            if (k->nvals)
                memcpy(na, k->vals, k->nvals * sizeof *na);
            kfree(k->vals);
            k->vals = na;
            k->capvals = nc;
        }
        v = kzalloc(sizeof *v);
        char *nm = kmalloc(nl + 1);
        if (!v || !nm) {
            kfree(v);
            kfree(nm);
            kfree(copy);
            return -ERROR_NOT_ENOUGH_MEMORY;
        }
        memcpy(nm, name, nl + 1);
        v->name = nm;
        k->vals[k->nvals++] = v;
    } else {
        kfree(v->data);
    }
    v->type = type;
    v->size = size;
    v->data = copy;
    key_touch(k, RN_LAST_SET);
    return 0;
}

/* hive loading: append without the duplicate check, timestamps or dirtying */
int key_append_value_raw(struct reg_key *k, const char *name, u32 nlen, u32 type, const void *data, u32 size)
{
    if (k->nvals == k->capvals) {
        u32 nc = k->capvals ? k->capvals * 2 : 4;
        struct reg_value **na = kmalloc(nc * sizeof *na);
        if (!na)
            return -ERROR_NOT_ENOUGH_MEMORY;
        if (k->nvals)
            memcpy(na, k->vals, k->nvals * sizeof *na);
        kfree(k->vals);
        k->vals = na;
        k->capvals = nc;
    }
    struct reg_value *v = kzalloc(sizeof *v);
    char *nm = kmalloc(nlen + 1);
    u8 *d = size ? kmalloc(size) : NULL;
    if (!v || !nm || (size && !d)) {
        kfree(v);
        kfree(nm);
        kfree(d);
        return -ERROR_NOT_ENOUGH_MEMORY;
    }
    memcpy(nm, name, nlen);
    nm[nlen] = 0;
    if (size)
        memcpy(d, data, size);
    v->name = nm;
    v->type = type;
    v->size = size;
    v->data = d;
    k->vals[k->nvals++] = v;
    return 0;
}

int key_delete_value(struct reg_key *k, const char *name)
{
    if (k->flags & RK_DELETED)
        return -ERROR_KEY_DELETED;
    if (!name)
        name = "";
    for (u32 i = 0; i < k->nvals; i++) {
        if (!stricmp(k->vals[i]->name, name)) {
            value_free(k->vals[i]);
            memmove(&k->vals[i], &k->vals[i + 1], (k->nvals - i - 1) * sizeof(struct reg_value *));
            k->nvals--;
            key_touch(k, RN_LAST_SET);
            return 0;
        }
    }
    return -ERROR_FILE_NOT_FOUND;
}

/* ------------------------------------------------------------------ roots */
static struct reg_key *ensure_path(struct reg_key *root, const char *path)
{
    struct reg_key *k;
    if (key_lookup(root, path, &k) == 0)
        return k;
    if (key_create(root, path, 0, &k, NULL) < 0)
        return NULL;
    return k;
}

struct reg_key *reg_root_for(u32 predefined, int *err)
{
    struct reg_key *k = NULL;
    switch (predefined) {
    case HKEY_LOCAL_MACHINE_V: k = reg_hklm; break;
    case HKEY_USERS_V: k = reg_hku; break;
    case HKEY_DYN_DATA_V: k = reg_dyn; break;
    case HKEY_CLASSES_ROOT_V: k = ensure_path(reg_hklm, "SOFTWARE\\Classes"); break;
    case HKEY_CURRENT_USER_V: k = ensure_path(reg_hku, ".DEFAULT"); break;
    case HKEY_CURRENT_CONFIG_V: k = ensure_path(reg_hklm, "Config\\0001"); break;
    default:
        if (err)
            *err = -ERROR_INVALID_HANDLE;
        return NULL;
    }
    if (!k && err)
        *err = -ERROR_NOT_ENOUGH_MEMORY;
    return k;
}

static const struct { const char *name; u32 key; } root_names[] = {
    { "HKEY_LOCAL_MACHINE", HKEY_LOCAL_MACHINE_V }, { "HKLM", HKEY_LOCAL_MACHINE_V },
    { "HKEY_CURRENT_USER", HKEY_CURRENT_USER_V },   { "HKCU", HKEY_CURRENT_USER_V },
    { "HKEY_CLASSES_ROOT", HKEY_CLASSES_ROOT_V },   { "HKCR", HKEY_CLASSES_ROOT_V },
    { "HKEY_USERS", HKEY_USERS_V },                 { "HKU", HKEY_USERS_V },
    { "HKEY_CURRENT_CONFIG", HKEY_CURRENT_CONFIG_V }, { "HKCC", HKEY_CURRENT_CONFIG_V },
    { "HKEY_DYN_DATA", HKEY_DYN_DATA_V },           { "HKDD", HKEY_DYN_DATA_V },
};

int reg_parse_root(const char *path, struct reg_key **root, const char **rest)
{
    while (*path == '\\')
        path++;
    const char *e = path;
    while (*e && *e != '\\')
        e++;
    u32 n = e - path;
    for (u32 i = 0; i < ARRAY_SIZE(root_names); i++) {
        if (strlen(root_names[i].name) == n && !strnicmp(root_names[i].name, path, n)) {
            int err = -ERROR_INVALID_HANDLE;
            *root = reg_root_for(root_names[i].key, &err);
            if (!*root)
                return err;
            *rest = e;
            return 0;
        }
    }
    return -ERROR_BAD_PATHNAME;
}

/* ------------------------------------------------------------------ bring-up */
static void hive_setup(struct hive *h, const char *label, const char *base, bool main, struct reg_key *root)
{
    strlcpy(h->label, label, sizeof h->label);
    strlcpy(h->base, base, sizeof h->base);
    h->main = main;
    h->persistent = false;
    h->root = root;
    strcpy(h->source, "memory");
    list_add_tail(&reg_hives, &h->link);
}

void reg_init_memory(void)
{
    if (reg_hklm)
        return;
    kmutex_init(&reg_lock, "registry");
    reg_hklm = key_new("HKEY_LOCAL_MACHINE", 18, &hive_system, RK_ROOT | RK_HIVE_ROOT);
    reg_hku = key_new("HKEY_USERS", 10, &hive_user, RK_ROOT | RK_HIVE_ROOT);
    reg_dyn = key_new("HKEY_DYN_DATA", 13, &hive_dyn, RK_ROOT | RK_HIVE_ROOT | RK_VOLATILE);
    if (!reg_hklm || !reg_hku || !reg_dyn)
        panic("registry: out of memory creating the root keys");
    hive_setup(&hive_system, "SYSTEM", "C:\\INFINITY\\SYSTEM", true, reg_hklm);
    hive_setup(&hive_user, "USER", "C:\\INFINITY\\USER", true, reg_hku);
    hive_setup(&hive_dyn, "DYN", "", false, reg_dyn);
    reg_ready = true;
}

/* ------------------------------------------------------------------ whole-tree moves */
/* move everything below src (values and subkeys) into dst, which must have
 * no subkeys of the same names; src itself is freed */
void key_graft(struct reg_key *dst, struct reg_key *src)
{
    key_drop_values(dst);
    for (u32 i = 0; i < src->nkids; i++) {
        struct reg_key *c = src->kids[i];
        if (key_add_child(dst, c) < 0) {
            c->parent = NULL;
            destroy_subtree(c);
            continue;
        }
        key_set_hive(c, dst->hive);
        if (dst->flags & RK_VOLATILE)
            c->flags |= RK_VOLATILE;
    }
    src->nkids = 0;
    dst->vals = src->vals;
    dst->nvals = src->nvals;
    dst->capvals = src->capvals;
    src->vals = NULL;
    src->nvals = src->capvals = 0;
    dst->last_write = src->last_write;
    key_free(src);
}

struct reg_key *key_take_contents(struct reg_key *k)
{
    struct reg_key *t = key_new("~", 1, k->hive, k->flags & RK_VOLATILE);
    if (!t)
        return NULL;
    t->kids = k->kids;
    t->nkids = k->nkids;
    t->capkids = k->capkids;
    for (u32 i = 0; i < t->nkids; i++)
        t->kids[i]->parent = t;
    t->vals = k->vals;
    t->nvals = k->nvals;
    t->capvals = k->capvals;
    k->kids = NULL;
    k->nkids = k->capkids = 0;
    k->vals = NULL;
    k->nvals = k->capvals = 0;
    return t;
}

static void copy_values(struct reg_key *dst, struct reg_key *src)
{
    for (u32 i = 0; i < src->nvals; i++) {
        struct reg_value *v = src->vals[i];
        key_set_value(dst, v->name, v->type, v->data, v->size);
    }
}

struct merge_frame { struct reg_key *s, *d; u32 i; };

/* copy every key and value of src over dst (dst wins nothing: src overwrites) */
int key_merge(struct reg_key *dst, struct reg_key *src)
{
    struct merge_frame *st = kmalloc(sizeof *st * (REG_MAX_DEPTH + 2));
    if (!st)
        return -ERROR_NOT_ENOUGH_MEMORY;
    copy_values(dst, src);
    int sp = 0;
    st[0].s = src;
    st[0].d = dst;
    st[0].i = 0;
    while (sp >= 0) {
        struct merge_frame *f = &st[sp];
        if (f->i >= f->s->nkids || sp >= REG_MAX_DEPTH) {
            sp--;
            continue;
        }
        struct reg_key *c = f->s->kids[f->i++];
        u32 nl = strlen(c->name);
        struct reg_key *d = key_child(f->d, c->name, nl);
        if (!d) {
            d = key_new(c->name, nl, f->d->hive, (c->flags | f->d->flags) & RK_VOLATILE);
            if (!d)
                continue;
            if (key_add_child(f->d, d) < 0) {
                key_free(d);
                continue;
            }
            key_touch_child(f->d, d);
        }
        copy_values(d, c);
        sp++;
        st[sp].s = c;
        st[sp].d = d;
        st[sp].i = 0;
    }
    kfree(st);
    return 0;
}
