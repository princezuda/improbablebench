/* XCOPY: copies files and directory trees.
 *   XCOPY source [destination] [/S] [/E] [/Y | /-Y] [/I] [/Q] [/L] */
#include "../conlib/conlib.h"

static HANDLE hout, herr, hin;
static int opt_s, opt_e, opt_y, opt_i, opt_q, opt_l, all_yes;
static int copied, failed;

static int ask(const char *q, const char *choices)
{
    HANDLE kbd = is_console(hin) ? hin : CreateFileA("CONIN$", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    h_puts(hout, q);
    for (;;) {
        int k = read_key(kbd);
        if (!k)
            k = choices[0];
        for (const char *c = choices; *c; c++)
            if (*c == k) {
                h_printf(hout, "%c\r\n", k);
                return k;
            }
    }
}

static void mkdirs(const char *d)
{
    char tmp[MAX_PATH];
    c_strlcpy(tmp, d, sizeof tmp);
    for (char *p = tmp + 3; *p; p++)
        if (*p == '\\') {
            *p = 0;
            CreateDirectoryA(tmp, NULL);
            *p = '\\';
        }
    CreateDirectoryA(tmp, NULL);
}

static void copy_tree(const char *sdir, const char *pat, const char *ddir, int top)
{
    char spec[MAX_PATH];
    path_join(spec, sizeof spec, sdir, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    int made = 0;
    if (opt_e && !top && !opt_l) {
        mkdirs(ddir);
        made = 1;
    }
    char (*subs)[MAX_PATH] = xalloc(64 * MAX_PATH);
    int nsub = 0;
    do {
        if (!c_strcmp(fd.cFileName, ".") || !c_strcmp(fd.cFileName, ".."))
            continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if ((opt_s || opt_e) && nsub < 64)
                c_strlcpy(subs[nsub++], fd.cFileName, MAX_PATH);
            continue;
        }
        if (!wild_match(pat, fd.cFileName) && !(fd.cAlternateFileName[0] && wild_match(pat, fd.cAlternateFileName)))
            continue;
        char src[MAX_PATH], dst[MAX_PATH];
        path_join(src, sizeof src, sdir, fd.cFileName);
        path_join(dst, sizeof dst, ddir, fd.cFileName);
        if (!opt_y && !all_yes && GetFileAttributesA(dst) != INVALID_FILE_ATTRIBUTES) {
            char q[MAX_PATH + 40];
            rtl_snprintf(q, sizeof q, "Overwrite %s (Yes/No/All)? ", dst);
            int k = ask(q, "YNA");
            if (k == 'N')
                continue;
            if (k == 'A')
                all_yes = 1;
        }
        if (!opt_q)
            h_printf(hout, "%s\r\n", src);
        if (opt_l) {
            copied++;
            continue;
        }
        if (!made) {
            mkdirs(ddir);
            made = 1;
        }
        if (CopyFileA(src, dst, FALSE))
            copied++;
        else {
            h_printf(herr, "File creation error - %s\r\n", dst);
            failed++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    for (int i = 0; i < nsub; i++) {
        char s[MAX_PATH], d[MAX_PATH];
        path_join(s, sizeof s, sdir, subs[i]);
        path_join(d, sizeof d, ddir, subs[i]);
        copy_tree(s, pat, d, 0);
    }
    xfree(subs);
}

int main(int argc, char **argv, char **envp)
{
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    herr = GetStdHandle(STD_ERROR_HANDLE);
    hin = GetStdHandle(STD_INPUT_HANDLE);
    const char *src = NULL, *dst = NULL;
    char env[64];
    if (GetEnvironmentVariableA("COPYCMD", env, sizeof env) && c_strstr(env, "/Y", 1) && !c_strstr(env, "/-Y", 1))
        opt_y = 1;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] == '/') {
            for (char *s = a + 1; *s; s++) {
                switch (c_toupper((u8)*s)) {
                case 'S': opt_s = 1; break;
                case 'E': opt_e = opt_s = 1; break;
                case 'Y': opt_y = 1; break;
                case '-': opt_y = 0; s++; break;
                case 'I': opt_i = 1; break;
                case 'Q': opt_q = 1; break;
                case 'L': opt_l = 1; break;
                case 'F': case 'V': case 'W': case 'C': case 'K': case 'R': case 'H': case '/': break;
                case '?':
                    h_puts(hout, "Copies files and directory trees.\r\n\r\n"
                                 "XCOPY source [destination] [/S [/E]] [/Y | /-Y] [/I] [/Q] [/L]\r\n\r\n"
                                 "  source       Specifies the file(s) to copy.\r\n"
                                 "  destination  Specifies the location and/or name of new files.\r\n"
                                 "  /S           Copies directories and subdirectories except empty ones.\r\n"
                                 "  /E           Copies directories and subdirectories, including empty ones.\r\n"
                                 "  /Y           Overwrites existing files without prompting.\r\n"
                                 "  /-Y          Prompts you before overwriting existing files.\r\n"
                                 "  /I           If destination does not exist and copying more than one file,\r\n"
                                 "               assumes that destination must be a directory.\r\n"
                                 "  /Q           Does not display file names while copying.\r\n"
                                 "  /L           Displays files that would be copied.\r\n");
                    return 0;
                default:
                    h_printf(herr, "Invalid switch - %s\r\n", a);
                    return 4;
                }
            }
            continue;
        }
        if (!src)
            src = a;
        else if (!dst)
            dst = a;
        else {
            h_printf(herr, "Too many parameters - %s\r\n", a);
            return 4;
        }
    }
    if (!src) {
        h_puts(herr, "Invalid number of parameters\r\n");
        return 4;
    }
    char sfull[MAX_PATH], sdir[MAX_PATH], pat[MAX_PATH], dfull[MAX_PATH];
    GetFullPathNameA(src, MAX_PATH, sfull, NULL);
    int l = (int)strlen(sfull);
    while (l > 3 && sfull[l - 1] == '\\')
        sfull[--l] = 0;
    if (!has_wild(sfull) && is_dir(sfull)) {
        c_strlcpy(sdir, sfull, sizeof sdir);
        c_strcpy(pat, "*.*");
    } else {
        c_strlcpy(sdir, sfull, sizeof sdir);
        char *b = (char *)base_name(sdir);
        c_strlcpy(pat, b, sizeof pat);
        if (b > sdir + 3)
            b[-1] = 0;
        else
            *b = 0;
        if (!file_exists(sfull) && !has_wild(pat)) {
            h_printf(herr, "File not found - %s\r\n", src);
            return 1;
        }
    }
    GetFullPathNameA(dst ? dst : ".", MAX_PATH, dfull, NULL);
    l = (int)strlen(dfull);
    int trailing = l > 3 && dfull[l - 1] == '\\';
    while (l > 3 && dfull[l - 1] == '\\')
        dfull[--l] = 0;
    if (!is_dir(dfull)) {
        int many = has_wild(pat) || opt_s || is_dir(sfull);
        int as_dir = trailing || opt_i;
        if (!as_dir && !many && file_exists(sfull)) {
            /* one file to a new name */
            if (!opt_q)
                h_printf(hout, "%s\r\n", sfull);
            if (!opt_l && !CopyFileA(sfull, dfull, FALSE)) {
                h_printf(herr, "File creation error - %s\r\n", dfull);
                return 4;
            }
            h_puts(hout, "1 File(s) copied\r\n");
            return 0;
        }
        if (!as_dir) {
            char q[MAX_PATH + 120];
            rtl_snprintf(q, sizeof q, "Does %s specify a file name\r\nor directory name on the target\r\n"
                                      "(F = file, D = directory)? ", dst ? dst : dfull);
            if (ask(q, "DF") == 'F') {
                h_puts(herr, "Cannot perform a cyclic copy\r\n");
                return 4;
            }
        }
    }
    copy_tree(sdir, pat, dfull, 1);
    h_printf(hout, "%d File(s) copied\r\n", copied);
    if (failed)
        return 4;
    return copied ? 0 : 1;
}
