/*
 * Infinity 95 registry: the kernel-internal interface.
 *
 * Other kernel code reads and writes the registry by path. A path starts
 * with a root name, long or short form:
 *
 *   HKEY_LOCAL_MACHINE  HKLM      HKEY_CURRENT_USER   HKCU
 *   HKEY_USERS          HKU       HKEY_CLASSES_ROOT   HKCR
 *   HKEY_CURRENT_CONFIG HKCC      HKEY_DYN_DATA       HKDD
 *
 * followed by backslash separated key names, e.g.
 *   reg_read_string("HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion",
 *                   "ProductName", buf, sizeof buf);
 *
 * Every function returns 0 or a negative Win32 error code (see fs.h), so a
 * result can be handed straight back to user mode. A NULL or empty value
 * name means the key's default (unnamed) value. Writes are persisted by the
 * lazy flusher a few seconds after the last change; call registry_flush()
 * to force it.
 */
#ifndef INF_REGISTRY_H
#define INF_REGISTRY_H
#include "types.h"

/* value types */
#define REG_NONE                0
#define REG_SZ                  1
#define REG_EXPAND_SZ           2
#define REG_BINARY              3
#define REG_DWORD               4
#define REG_DWORD_BIG_ENDIAN    5
#define REG_LINK                6
#define REG_MULTI_SZ            7

/* predefined keys, as user mode passes them */
#define HKEY_CLASSES_ROOT_V     0x80000000u
#define HKEY_CURRENT_USER_V     0x80000001u
#define HKEY_LOCAL_MACHINE_V    0x80000002u
#define HKEY_USERS_V            0x80000003u
#define HKEY_PERFORMANCE_DATA_V 0x80000004u
#define HKEY_CURRENT_CONFIG_V   0x80000005u
#define HKEY_DYN_DATA_V         0x80000006u

/* registry specific Win32 errors */
#define ERROR_NO_MORE_ITEMS         259
#define ERROR_BADDB                 1009
#define ERROR_BADKEY                1010
#define ERROR_CANTOPEN              1011
#define ERROR_CANTREAD              1012
#define ERROR_CANTWRITE             1013
#define ERROR_REGISTRY_RECOVERED    1014
#define ERROR_REGISTRY_CORRUPT      1015
#define ERROR_REGISTRY_IO_FAILED    1016
#define ERROR_NOT_REGISTRY_FILE     1017
#define ERROR_KEY_DELETED           1018
#define ERROR_KEY_HAS_CHILDREN      1020
#define ERROR_CHILD_MUST_BE_VOLATILE 1021

/* limits (Windows 95 style) */
#define REG_MAX_KEY_NAME     255        /* one key name component */
#define REG_MAX_VALUE_NAME   255
#define REG_MAX_PATH         1024       /* a full subkey path in one call */
#define REG_MAX_DATA         (1024 * 1024)
#define REG_MAX_DEPTH        512

int reg_read_value(const char *path, const char *name, u32 *type, void *buf, u32 *size);
int reg_read_string(const char *path, const char *name, char *buf, u32 size);   /* SZ / EXPAND_SZ */
int reg_read_dword(const char *path, const char *name, u32 *out);               /* DWORD, or 4 byte BINARY */
u32 reg_get_dword(const char *path, const char *name, u32 def);
int reg_write_value(const char *path, const char *name, u32 type, const void *data, u32 size);
int reg_write_string(const char *path, const char *name, const char *s);
int reg_write_expand_string(const char *path, const char *name, const char *s);
int reg_write_dword(const char *path, const char *name, u32 v);
int reg_write_binary(const char *path, const char *name, const void *data, u32 size);
int reg_create_key(const char *path);
int reg_delete_value(const char *path, const char *name);
int reg_delete_key(const char *path);          /* the whole subtree, like Windows 95 */
bool reg_key_exists(const char *path);

void registry_init(void);       /* after the file systems are mounted */
void registry_flush(void);      /* write every changed hive now */
void registry_sync_devices(void); /* refresh HKLM\Enum from the device list */

#endif
