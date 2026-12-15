/* Registry internals shared by the files in kernel/registry. */
#ifndef INF_REGINT_H
#define INF_REGINT_H
#include "kernel.h"
#include "fs.h"
#include "registry.h"

/* key flags */
#define RK_VOLATILE   0x0001    /* never written to a hive file */
#define RK_DELETED    0x0002    /* detached; kept only while handles remain */
#define RK_HIVE_ROOT  0x0004    /* top key of a hive */
#define RK_ROOT       0x0008    /* HKEY_LOCAL_MACHINE, HKEY_USERS, HKEY_DYN_DATA */
#define RK_STORED     0x00FF    /* flags kept in the hive file (masked below) */

/* change notification filters (RegNotifyChangeKeyValue) */
#define RN_NAME       0x1
#define RN_ATTRIBUTES 0x2
#define RN_LAST_SET   0x4
#define RN_SECURITY   0x8

struct reg_value {
    char *name;                 /* "" is the default value */
    u32 type;
    u32 size;
    u8 *data;
};

struct hive;
struct reg_key {
    char *name;
    struct reg_key *parent;
    struct hive *hive;
    struct reg_key **kids;      /* creation order: enumeration is stable */
    u32 nkids, capkids;
    struct reg_value **vals;    /* creation order */
    u32 nvals, capvals;
    u64 last_write;             /* FILETIME, 100 ns since 1601 */
    u32 refs;                   /* open handles (tree membership is not counted) */
    u32 flags;
    void (*refresh)(struct reg_key *k);  /* dynamic data provider (HKEY_DYN_DATA) */
    struct list notifies;
};

struct hive {
    struct list link;
    char label[12];             /* SYSTEM, USER, or the loaded key's name */
    char base[MAX_PATH];        /* main hive: path without extension; loaded hive: exact file */
    bool main;                  /* SYSTEM.DAT / USER.DAT with .DA0 backup rotation */
    bool persistent;
    struct reg_key *root;
    volatile bool dirty;
    u64 first_dirty, last_change, retry_at;
    u32 generation;
    u32 fails;
    u32 saves;                  /* successful saves since boot */
    u64 saved_at;               /* ticks of the last successful save */
    char source[64];            /* what the contents were loaded from */
};

struct reg_handle {
    struct reg_key *key;
    u32 access;
    struct list notifies;
};

struct reg_notify {
    struct list klink;          /* on key->notifies */
    struct list hlink;          /* on the handle's list */
    struct kobj *event;
    struct reg_handle *owner;   /* NULL: registered on a predefined key */
    struct reg_key *key;
    u32 filter;
    bool subtree;
};

extern struct kmutex_simple reg_lock;
extern struct reg_key *reg_hklm, *reg_hku, *reg_dyn;
extern struct hive hive_system, hive_user, hive_dyn;
extern struct list reg_hives;
extern bool reg_ready;

#define REG_LOCK()   kmutex_lock(&reg_lock)
#define REG_UNLOCK() kmutex_unlock(&reg_lock)

/* tree.c */
u64 reg_now(void);
struct reg_key *key_new(const char *name, u32 nlen, struct hive *h, u32 flags);
void key_free(struct reg_key *k);
void key_ref(struct reg_key *k);
void key_unref(struct reg_key *k);
int key_add_child(struct reg_key *parent, struct reg_key *kid);
struct reg_key *key_child(struct reg_key *k, const char *name, u32 nlen);
int key_lookup(struct reg_key *base, const char *path, struct reg_key **out);
int key_create(struct reg_key *base, const char *path, u32 flags, struct reg_key **out, u32 *disposition);
int key_delete_tree(struct reg_key *k);
void key_clear(struct reg_key *k);          /* drop every value and subkey, keep the key */
void key_destroy_detached(struct reg_key *k); /* free a tree that is not linked anywhere */
int key_walk(struct reg_key *root, int (*pre)(struct reg_key *, void *, int),
             int (*post)(struct reg_key *, void *, int), void *ctx);
int key_merge(struct reg_key *dst, struct reg_key *src);  /* copy src's keys and values over dst */
void key_graft(struct reg_key *dst, struct reg_key *src); /* move src's contents into an empty dst */
int key_append_value_raw(struct reg_key *k, const char *name, u32 nlen, u32 type, const void *data, u32 size);
struct reg_key *key_take_contents(struct reg_key *k);   /* detach k's values and subkeys into a new key */
struct reg_value *key_value(struct reg_key *k, const char *name);
int key_set_value(struct reg_key *k, const char *name, u32 type, const void *data, u32 size);
int key_delete_value(struct reg_key *k, const char *name);
void key_touch(struct reg_key *k, u32 what);  /* timestamps, dirty, notifications */
void key_set_hive(struct reg_key *k, struct hive *h);
bool key_persistent(struct reg_key *k);
int key_full_path(struct reg_key *k, char *out, u32 n);
struct reg_key *reg_root_for(u32 predefined, int *err);   /* resolves HKCR / HKCU / HKCC */
int reg_parse_root(const char *path, struct reg_key **root, const char **rest);
void hive_mark_dirty(struct hive *h);
void reg_detach_notifies(struct reg_handle *h);
int reg_add_notify(struct reg_key *k, struct reg_handle *h, struct kobj *event, bool subtree, u32 filter);
void reg_init_memory(void);
bool reg_name_ok(const char *s, u32 n, u32 max);

/* hive.c */
int hive_serialize(struct reg_key *root, const char *label, u32 generation, u8 **out, u32 *outlen);
int hive_parse(const u8 *buf, u32 len, const char *expect_label, struct hive *h, struct reg_key **root, u32 *gen,
               u64 *saved, const char **why);
int hive_save(struct hive *h);
int hive_save_file(struct reg_key *k, const char *path, bool must_not_exist);
int hive_load_file(const char *path, struct hive *h, struct reg_key **root);
void hive_load_main(struct hive *h);
int registry_flush_all(void);
void reg_wake_flusher(void);
void reg_save_lock(void);
void reg_save_unlock(void);

/* defaults.c */
void reg_apply_defaults(void);

/* hardware.c */
void reg_build_volatile(void);
void reg_sample_perf(void);
void reg_publish_status(void);
void reg_refresh(struct reg_key *k);     /* run dynamic data providers for k and its ancestors */

#endif
