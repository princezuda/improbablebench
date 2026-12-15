/* SORT: sorts the lines of a file or of standard input.
 *   SORT [/R] [/+n] [[drive:][path]filename]
 * Case is ignored, as in MS-DOS. */
#include "../conlib/conlib.h"

static int col, rev;

static int line_cmp(const char *a, const char *b)
{
    int la = (int)strlen(a), lb = (int)strlen(b);
    a += col < la ? col : la;
    b += col < lb ? col : lb;
    int c = c_stricmp(a, b);
    if (!c)
        c = c_strcmp(a, b);
    return rev ? -c : c;
}

/* merge sort of an array of line pointers */
static void msort(char **v, char **tmp, int n)
{
    if (n < 2)
        return;
    int h = n / 2;
    msort(v, tmp, h);
    msort(v + h, tmp, n - h);
    int i = 0, j = h, k = 0;
    while (i < h && j < n)
        tmp[k++] = line_cmp(v[i], v[j]) <= 0 ? v[i++] : v[j++];
    while (i < h)
        tmp[k++] = v[i++];
    while (j < n)
        tmp[k++] = v[j++];
    memcpy(v, tmp, n * sizeof *v);
}

int main(int argc, char **argv, char **envp)
{
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE), in = GetStdHandle(STD_INPUT_HANDLE);
    const char *file = NULL;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] == '/' && c_toupper((u8)a[1]) == 'R')
            rev = 1;
        else if (a[0] == '/' && a[1] == '+')
            col = (int)c_atol(a + 2) - 1;
        else if (a[0] == '/' && a[1] == '?') {
            h_puts(hout, "Sorts input and writes results to the screen, a file, or another device.\r\n\r\n"
                         "SORT [/R] [/+n] [[drive:][path]filename]\r\n\r\n"
                         "  /R    Reverses the sort order; that is, sorts Z to A, then 9 to 0.\r\n"
                         "  /+n   Sorts the file according to characters in column n.\r\n");
            return 0;
        } else if (a[0] == '/') {
            h_printf(GetStdHandle(STD_ERROR_HANDLE), "SORT: Invalid switch - %s\r\n", a);
            return 1;
        } else
            file = a;
    }
    if (col < 0)
        col = 0;
    if (file) {
        in = CreateFileA(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (in == INVALID_HANDLE_VALUE) {
            h_printf(GetStdHandle(STD_ERROR_HANDLE), "File not found - %s\r\n", file);
            return 1;
        }
    }
    struct lreader *r = xalloc(sizeof *r);
    r->h = in;
    int cap = 256, n = 0, len;
    char **v = xalloc(cap * sizeof *v);
    char *line = xalloc(8192);
    while ((len = lr_getline(r, line, 8192, NULL)) >= 0) {
        if (n == cap) {
            cap *= 2;
            v = xrealloc(v, cap * sizeof *v);
        }
        v[n++] = xstrdup(line);
    }
    char **tmp = xalloc((n + 1) * sizeof *tmp);
    msort(v, tmp, n);
    for (int i = 0; i < n; i++) {
        h_puts(hout, v[i]);
        h_puts(hout, "\r\n");
    }
    return 0;
}
