/* MORE: shows a file or standard input one screen at a time.
 *   MORE [drive:][path]filename     MORE < filename     command | MORE
 * Keys at "-- More --": space a page, Enter a line, Q quits. */
#include "../conlib/conlib.h"

static HANDLE hout, kbd;
static int rows = 25, cols = 80, shown;

static int more_prompt(void)
{
    h_puts(hout, "-- More --");
    int k = read_key(kbd);
    h_puts(hout, "\r          \r");
    if (k == 'Q' || k == 3)
        return -1;
    if (k == '\r')
        shown = rows - 2;   /* one more line */
    else
        shown = 0;
    return 0;
}

static int page(HANDLE in, int paging)
{
    struct lreader *r = xalloc(sizeof *r);
    r->h = in;
    char *line = xalloc(8192);
    int len, rc = 0;
    while ((len = lr_getline(r, line, 8192, NULL)) >= 0) {
        h_write(hout, line, len);
        h_puts(hout, "\r\n");
        if (!paging)
            continue;
        /* long lines take several rows on the screen */
        shown += len ? (len + cols - 1) / cols : 1;
        if (shown >= rows - 1 && more_prompt() < 0) {
            rc = -1;
            break;
        }
    }
    xfree(line);
    xfree(r);
    return rc;
}

int main(int argc, char **argv, char **envp)
{
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO bi;
    int paging = GetConsoleScreenBufferInfo(hout, &bi);
    if (paging) {
        rows = bi.srWindow.Bottom - bi.srWindow.Top + 1;
        cols = bi.dwSize.X;
    }
    /* keys come from the keyboard even when the text is piped in */
    kbd = is_console(in) ? in : CreateFileA("CONIN$", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (!is_console(kbd))
        paging = 0;
    int nfiles = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '/') {
            if (argv[i][1] == '?') {
                h_puts(hout, "Displays output one screen at a time.\r\n\r\n"
                             "MORE [drive:][path]filename\r\nMORE < [drive:][path]filename\r\n"
                             "command-name | MORE [drive:][path][filename]\r\n");
                return 0;
            }
            continue;
        }
        nfiles++;
        HANDLE h = CreateFileA(argv[i], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) {
            h_printf(GetStdHandle(STD_ERROR_HANDLE), "File not found - %s\r\n", argv[i]);
            continue;
        }
        int r = page(h, paging);
        CloseHandle(h);
        if (r < 0)
            break;
    }
    if (!nfiles)
        page(in, paging);
    return 0;
}
