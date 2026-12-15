/* FIND: searches for a text string in files or in standard input.
 *   FIND [/V] [/C] [/N] [/I] "string" [[drive:][path]filename[ ...]]
 * Exit code 0 when a line matched, 1 when none did, 2 on an error. */
#include "../conlib/conlib.h"

static HANDLE hout, herr;
static int opt_v, opt_c, opt_n, opt_i;

static void usage(void)
{
    h_puts(hout, "Searches for a text string in a file or files.\r\n\r\n"
                 "FIND [/V] [/C] [/N] [/I] \"string\" [[drive:][path]filename[ ...]]\r\n\r\n"
                 "  /V        Displays all lines NOT containing the specified string.\r\n"
                 "  /C        Displays only the count of lines containing the string.\r\n"
                 "  /N        Displays line numbers with the displayed lines.\r\n"
                 "  /I        Ignores the case of characters when searching for the string.\r\n"
                 "  \"string\"  Specifies the text string to find.\r\n"
                 "  filename  Specifies a file or files to search.\r\n\r\n"
                 "If a pathname is not specified, FIND searches the text typed at the prompt\r\n"
                 "or piped from another command.\r\n");
}

static int search(HANDLE h, const char *str, const char *label)
{
    struct lreader *r = xalloc(sizeof *r);
    r->h = h;
    char *line = xalloc(8192);
    int n = 0, count = 0, len;
    if (label && !opt_c)
        h_printf(hout, "\r\n---------- %s\r\n", label);
    while ((len = lr_getline(r, line, 8192, NULL)) >= 0) {
        n++;
        int hit = c_strstr(line, str, opt_i) != NULL;
        if (hit == opt_v)
            continue;
        count++;
        if (opt_c)
            continue;
        if (opt_n)
            h_printf(hout, "[%d]", n);
        h_write(hout, line, len);
        h_puts(hout, "\r\n");
    }
    if (opt_c) {
        if (label)
            h_printf(hout, "\r\n---------- %s: %d\r\n", label, count);
        else
            h_printf(hout, "%d\r\n", count);
    }
    xfree(line);
    xfree(r);
    return count;
}

int main(int argc, char **argv, char **envp)
{
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    herr = GetStdHandle(STD_ERROR_HANDLE);
    const char *str = NULL;
    const char *files[64];
    int nf = 0;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] == '/' && a[1] && !str) {
            for (char *s = a + 1; *s; s++) {
                switch (c_toupper((u8)*s)) {
                case 'V': opt_v = 1; break;
                case 'C': opt_c = 1; break;
                case 'N': opt_n = 1; break;
                case 'I': opt_i = 1; break;
                case '/': break;
                case '?': usage(); return 0;
                default:
                    h_printf(herr, "FIND: Invalid switch\r\n");
                    return 2;
                }
            }
            continue;
        }
        if (!str)
            str = a;
        else if (nf < 64)
            files[nf++] = a;
    }
    if (!str) {
        h_puts(herr, "FIND: Parameter format not correct\r\n");
        return 2;
    }
    int total = 0, rc = 0;
    if (!nf) {
        total = search(GetStdHandle(STD_INPUT_HANDLE), str, NULL);
    } else {
        for (int i = 0; i < nf; i++) {
            char full[MAX_PATH], dir[MAX_PATH];
            GetFullPathNameA(files[i], MAX_PATH, full, NULL);
            c_strlcpy(dir, full, sizeof dir);
            *(char *)base_name(dir) = 0;
            WIN32_FIND_DATAA fd;
            HANDLE fh = FindFirstFileA(full, &fd);
            if (fh == INVALID_HANDLE_VALUE) {
                h_printf(herr, "File not found - %s\r\n", files[i]);
                rc = 2;
                continue;
            }
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    continue;
                char path[MAX_PATH], label[MAX_PATH];
                path_join(path, sizeof path, dir, fd.cFileName);
                HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
                if (h == INVALID_HANDLE_VALUE)
                    continue;
                c_strlcpy(label, has_wild(files[i]) ? fd.cFileName : files[i], sizeof label);
                c_strupr(label);
                total += search(h, str, label);
                CloseHandle(h);
            } while (FindNextFileA(fh, &fd));
            FindClose(fh);
        }
    }
    if (rc)
        return rc;
    return total ? 0 : 1;
}
