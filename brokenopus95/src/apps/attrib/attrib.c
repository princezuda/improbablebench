/* ATTRIB: displays or changes file attributes.
 *   ATTRIB [+R | -R] [+A | -A] [+S | -S] [+H | -H] [[drive:][path]filename] [/S] */
#include "../conlib/conlib.h"

static HANDLE hout, herr;
static DWORD set_bits, clr_bits;
static int opt_s, found;

static void one(const char *path, DWORD a)
{
    if (set_bits || clr_bits) {
        DWORD n = (a & ~clr_bits) | set_bits;
        n &= FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM | FILE_ATTRIBUTE_ARCHIVE;
        if (!SetFileAttributesA(path, n ? n : FILE_ATTRIBUTE_NORMAL))
            h_printf(herr, "Unable to change attributes - %s\r\n", path);
        return;
    }
    h_printf(hout, "%c  %c%c%c     %s\r\n", (a & FILE_ATTRIBUTE_ARCHIVE) ? 'A' : ' ',
             (a & FILE_ATTRIBUTE_SYSTEM) ? 'S' : ' ', (a & FILE_ATTRIBUTE_HIDDEN) ? 'H' : ' ',
             (a & FILE_ATTRIBUTE_READONLY) ? 'R' : ' ', path);
}

static void walk(const char *dir, const char *pat)
{
    char spec[MAX_PATH];
    path_join(spec, sizeof spec, dir, "*.*");
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    char (*subs)[MAX_PATH] = xalloc(64 * MAX_PATH);
    int nsub = 0;
    do {
        if (!c_strcmp(fd.cFileName, ".") || !c_strcmp(fd.cFileName, ".."))
            continue;
        int d = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (d && opt_s && nsub < 64)
            c_strlcpy(subs[nsub++], fd.cFileName, MAX_PATH);
        if (d)
            continue;
        if (!wild_match(pat, fd.cFileName) && !(fd.cAlternateFileName[0] && wild_match(pat, fd.cAlternateFileName)))
            continue;
        char p[MAX_PATH];
        path_join(p, sizeof p, dir, fd.cFileName);
        one(p, fd.dwFileAttributes);
        found++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    for (int i = 0; i < nsub; i++) {
        char s[MAX_PATH];
        path_join(s, sizeof s, dir, subs[i]);
        walk(s, pat);
    }
    xfree(subs);
}

int main(int argc, char **argv, char **envp)
{
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    herr = GetStdHandle(STD_ERROR_HANDLE);
    const char *spec[32];
    int ns = 0;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if ((a[0] == '+' || a[0] == '-') && a[1]) {
            DWORD bit = 0;
            switch (c_toupper((u8)a[1])) {
            case 'R': bit = FILE_ATTRIBUTE_READONLY; break;
            case 'A': bit = FILE_ATTRIBUTE_ARCHIVE; break;
            case 'S': bit = FILE_ATTRIBUTE_SYSTEM; break;
            case 'H': bit = FILE_ATTRIBUTE_HIDDEN; break;
            default:
                h_printf(herr, "Invalid switch - %s\r\n", a);
                return 1;
            }
            if (a[0] == '+')
                set_bits |= bit;
            else
                clr_bits |= bit;
            continue;
        }
        if (a[0] == '/') {
            if (c_toupper((u8)a[1]) == 'S')
                opt_s = 1;
            else if (a[1] == '?') {
                h_puts(hout, "Displays or changes file attributes.\r\n\r\n"
                             "ATTRIB [+R | -R] [+A | -A] [+S | -S] [+H | -H] [[drive:][path]filename] [/S]\r\n\r\n"
                             "  +   Sets an attribute.          -   Clears an attribute.\r\n"
                             "  R   Read-only file attribute.   A   Archive file attribute.\r\n"
                             "  S   System file attribute.      H   Hidden file attribute.\r\n"
                             "  /S  Processes files in all directories in the specified path.\r\n");
                return 0;
            }
            continue;
        }
        if (ns < 32)
            spec[ns++] = a;
    }
    if (!ns)
        spec[ns++] = "*.*";
    for (int i = 0; i < ns; i++) {
        char full[MAX_PATH], dir[MAX_PATH], pat[MAX_PATH];
        GetFullPathNameA(spec[i], MAX_PATH, full, NULL);
        if (!has_wild(full) && is_dir(full) && !(set_bits | clr_bits)) {
            c_strlcpy(dir, full, sizeof dir);
            c_strcpy(pat, "*.*");
        } else {
            c_strlcpy(dir, full, sizeof dir);
            char *b = (char *)base_name(dir);
            c_strlcpy(pat, b, sizeof pat);
            if (b > dir + 3)
                b[-1] = 0;
            else
                *b = 0;
        }
        int before = found;
        walk(dir, pat);
        if (found == before) {
            /* a directory named directly can have its attributes changed */
            DWORD a = GetFileAttributesA(full);
            if (a != INVALID_FILE_ATTRIBUTES) {
                one(full, a);
                found++;
            } else
                h_printf(herr, "File not found - %s\r\n", spec[i]);
        }
    }
    return found ? 0 : 1;
}
