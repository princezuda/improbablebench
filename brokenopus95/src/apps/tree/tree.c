/* TREE: draws the folder structure of a drive or path.
 *   TREE [drive:][path] [/F] [/A] */
#include "../conlib/conlib.h"

static HANDLE hout;
static int opt_f, opt_a;
static int ndirs;

/* code page 437 line drawing, or plain ASCII with /A */
static const char *s_branch(void) { return opt_a ? "+---" : "\xC3\xC4\xC4\xC4"; }
static const char *s_last(void) { return opt_a ? "\\---" : "\xC0\xC4\xC4\xC4"; }
static const char *s_bar(void) { return opt_a ? "|   " : "\xB3   "; }

struct name {
    char n[MAX_PATH];
    int dir;
};

static int list(const char *dir, struct name **out)
{
    char spec[MAX_PATH];
    path_join(spec, sizeof spec, dir, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec, &fd);
    int n = 0, cap = 32;
    struct name *v = xalloc(cap * sizeof *v);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!c_strcmp(fd.cFileName, ".") || !c_strcmp(fd.cFileName, ".."))
                continue;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
                continue;
            int d = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (!d && !opt_f)
                continue;
            if (n == cap) {
                cap *= 2;
                v = xrealloc(v, cap * sizeof *v);
            }
            c_strlcpy(v[n].n, fd.cFileName, MAX_PATH);
            v[n].dir = d;
            n++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    /* files first, then folders, each by name */
    for (int i = 1; i < n; i++) {
        struct name t = v[i];
        int j = i - 1;
        while (j >= 0 && (v[j].dir > t.dir || (v[j].dir == t.dir && c_stricmp(v[j].n, t.n) > 0))) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = t;
    }
    *out = v;
    return n;
}

static void walk(const char *dir, const char *prefix)
{
    struct name *v;
    int n = list(dir, &v);
    int ndir = 0;
    for (int i = 0; i < n; i++)
        ndir += v[i].dir;
    int seen = 0;
    for (int i = 0; i < n; i++) {
        if (!v[i].dir) {
            /* files hang under the folder, with the bar if folders follow */
            h_printf(hout, "%s%s%s\r\n", prefix, ndir ? s_bar() : "    ", v[i].n);
            if (i + 1 < n && v[i + 1].dir)
                h_printf(hout, "%s%s\r\n", prefix, ndir ? s_bar() : "");
            continue;
        }
        seen++;
        ndirs++;
        int last = seen == ndir;
        h_printf(hout, "%s%s%s\r\n", prefix, last ? s_last() : s_branch(), v[i].n);
        char sub[MAX_PATH], np[512];
        path_join(sub, sizeof sub, dir, v[i].n);
        rtl_snprintf(np, sizeof np, "%s%s", prefix, last ? "    " : s_bar());
        walk(sub, np);
    }
    xfree(v);
}

int main(int argc, char **argv, char **envp)
{
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] == '/') {
            char s = (char)c_toupper((u8)a[1]);
            if (s == 'F')
                opt_f = 1;
            else if (s == 'A')
                opt_a = 1;
            else if (s == '?') {
                h_puts(hout, "Graphically displays the folder structure of a drive or path.\r\n\r\n"
                             "TREE [drive:][path] [/F] [/A]\r\n\r\n"
                             "  /F   Displays the names of the files in each folder.\r\n"
                             "  /A   Uses ASCII instead of extended characters.\r\n");
                return 0;
            } else {
                h_printf(GetStdHandle(STD_ERROR_HANDLE), "Invalid switch - %s\r\n", a);
                return 1;
            }
        } else
            path = a;
    }
    char full[MAX_PATH];
    GetFullPathNameA(path ? path : ".", MAX_PATH, full, NULL);
    int l = (int)strlen(full);
    while (l > 3 && full[l - 1] == '\\')
        full[--l] = 0;
    if (!is_dir(full)) {
        h_printf(GetStdHandle(STD_ERROR_HANDLE), "Invalid path - %s\r\n", path ? path : full);
        return 1;
    }
    char root[4] = { full[0], ':', '\\', 0 }, label[64] = "";
    DWORD serial = 0;
    GetVolumeInformationA(root, label, sizeof label, &serial, NULL, NULL, NULL, 0);
    h_printf(hout, "Folder PATH listing for volume %s\r\n", label[0] ? label : "(no label)");
    h_printf(hout, "Volume serial number is %04X-%04X\r\n", serial >> 16, serial & 0xFFFF);
    h_printf(hout, "%s\r\n", full);
    walk(full, "");
    if (!ndirs)
        h_puts(hout, "No subfolders exist\r\n");
    return 0;
}
