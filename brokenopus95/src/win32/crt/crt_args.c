/* Application startup for Infinity 95 programs (no MinGW runtime). */
#include <windows.h>

/* split a command line the way the Microsoft C runtime does */
int crt_split_args(char *cmd, char **argv, int max)
{
    int argc = 0;
    char *p = cmd, *out = cmd;
    while (*p) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        if (argc < max)
            argv[argc] = out;
        argc++;
        int quoted = 0;
        while (*p && (quoted || (*p != ' ' && *p != '\t'))) {
            if (*p == '\\') {
                int bs = 0;
                while (*p == '\\') {
                    bs++;
                    p++;
                }
                if (*p == '"') {
                    for (int i = 0; i < bs / 2; i++)
                        *out++ = '\\';
                    if (bs & 1)
                        *out++ = *p++;
                } else {
                    for (int i = 0; i < bs; i++)
                        *out++ = '\\';
                }
            } else if (*p == '"') {
                quoted = !quoted;
                p++;
            } else {
                *out++ = *p++;
            }
        }
        if (*p)
            p++;
        *out++ = 0;
    }
    if (argc < max)
        argv[argc] = 0;
    return argc;
}

