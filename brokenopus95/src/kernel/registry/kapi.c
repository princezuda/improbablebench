/* Registry access by path for kernel code (see registry.h). Safe from any
 * kernel thread; not from interrupt context (the registry lock can block). */
#include "regint.h"

static int path_key(const char *path, bool create, struct reg_key **out)
{
    struct reg_key *root;
    const char *rest;
    if (!path)
        return -ERROR_INVALID_PARAMETER;
    int r = reg_parse_root(path, &root, &rest);
    if (r < 0)
        return r;
    if (strlen(rest) > REG_MAX_PATH)
        return -ERROR_INVALID_PARAMETER;
    return create ? key_create(root, rest, 0, out, NULL) : key_lookup(root, rest, out);
}

int reg_read_value(const char *path, const char *name, u32 *type, void *buf, u32 *size)
{
    reg_init_memory();
    struct reg_key *k;
    REG_LOCK();
    int r = path_key(path, false, &k);
    if (r == 0) {
        reg_refresh(k);
        struct reg_value *v = key_value(k, name);
        if (!v)
            r = -ERROR_FILE_NOT_FOUND;
        else {
            if (type)
                *type = v->type;
            if (buf && size) {
                if (v->size > *size)
                    r = -ERROR_MORE_DATA;
                else
                    memcpy(buf, v->data, v->size);
            }
            if (size)
                *size = v->size;
        }
    }
    REG_UNLOCK();
    return r;
}

int reg_read_string(const char *path, const char *name, char *buf, u32 size)
{
    if (!buf || !size)
        return -ERROR_INVALID_PARAMETER;
    u32 type, n = size - 1;
    int r = reg_read_value(path, name, &type, buf, &n);
    if (r == 0 && type != REG_SZ && type != REG_EXPAND_SZ)
        r = -1804;      /* ERROR_INVALID_DATATYPE */
    if (r < 0) {
        buf[0] = 0;
        return r;
    }
    buf[n] = 0;
    return 0;
}

int reg_read_dword(const char *path, const char *name, u32 *out)
{
    u8 b[4];
    u32 type, n = 4;
    int r = reg_read_value(path, name, &type, b, &n);
    if (r < 0)
        return r;
    if (n != 4 || (type != REG_DWORD && type != REG_BINARY && type != REG_DWORD_BIG_ENDIAN))
        return -1804;
    *out = type == REG_DWORD_BIG_ENDIAN ? ((u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3])
                                        : ((u32)b[3] << 24 | (u32)b[2] << 16 | (u32)b[1] << 8 | b[0]);
    return 0;
}

u32 reg_get_dword(const char *path, const char *name, u32 def)
{
    u32 v;
    return reg_read_dword(path, name, &v) == 0 ? v : def;
}

int reg_write_value(const char *path, const char *name, u32 type, const void *data, u32 size)
{
    reg_init_memory();
    struct reg_key *k;
    REG_LOCK();
    int r = path_key(path, true, &k);
    if (r == 0)
        r = key_set_value(k, name, type, data, size);
    REG_UNLOCK();
    return r;
}

int reg_write_string(const char *path, const char *name, const char *s)
{
    return reg_write_value(path, name, REG_SZ, s, strlen(s) + 1);
}

int reg_write_expand_string(const char *path, const char *name, const char *s)
{
    return reg_write_value(path, name, REG_EXPAND_SZ, s, strlen(s) + 1);
}

int reg_write_dword(const char *path, const char *name, u32 v)
{
    return reg_write_value(path, name, REG_DWORD, &v, 4);
}

int reg_write_binary(const char *path, const char *name, const void *data, u32 size)
{
    return reg_write_value(path, name, REG_BINARY, data, size);
}

int reg_create_key(const char *path)
{
    reg_init_memory();
    struct reg_key *k;
    REG_LOCK();
    int r = path_key(path, true, &k);
    REG_UNLOCK();
    return r;
}

int reg_delete_value(const char *path, const char *name)
{
    reg_init_memory();
    struct reg_key *k;
    REG_LOCK();
    int r = path_key(path, false, &k);
    if (r == 0)
        r = key_delete_value(k, name);
    REG_UNLOCK();
    return r;
}

int reg_delete_key(const char *path)
{
    reg_init_memory();
    struct reg_key *k;
    REG_LOCK();
    int r = path_key(path, false, &k);
    if (r == 0)
        r = key_delete_tree(k);
    REG_UNLOCK();
    return r;
}

bool reg_key_exists(const char *path)
{
    reg_init_memory();
    struct reg_key *k;
    REG_LOCK();
    int r = path_key(path, false, &k);
    REG_UNLOCK();
    return r == 0;
}
