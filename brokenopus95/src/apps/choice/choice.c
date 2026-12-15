/* CHOICE: waits for the user to choose one of a set of keys.
 *   CHOICE [/C[:]choices] [/N] [/S] [/T[:]c,nn] [text]
 * The exit code is the position of the key chosen (1 for the first). */
#include "../conlib/conlib.h"

int main(int argc, char **argv, char **envp)
{
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE), herr = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    char choices[64] = "YN", text[512] = "";
    int nolist = 0, casesens = 0, tdef = 0, tsecs = -1;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (a[0] == '/' && a[1]) {
            char s = (char)c_toupper((u8)a[1]);
            const char *v = a + 2;
            if (*v == ':')
                v++;
            if (s == 'C') {
                c_strlcpy(choices, v, sizeof choices);
            } else if (s == 'N') {
                nolist = 1;
            } else if (s == 'S') {
                casesens = 1;
            } else if (s == 'T') {
                /* /T:c,nn */
                tdef = v[0];
                if (v[0] && v[1] == ',')
                    tsecs = (int)c_atol(v + 2);
                if (tsecs < 0 || tsecs > 99 || !tdef) {
                    h_puts(herr, "CHOICE: Timeout default not in specified (or default) choices.\r\n");
                    return 255;
                }
            } else if (s == '?') {
                h_puts(hout, "Waits for the user to choose one of a set of choices.\r\n\r\n"
                             "CHOICE [/C[:]choices] [/N] [/S] [/T[:]c,nn] [text]\r\n\r\n"
                             "  /C[:]choices  Specifies allowable keys. Default is YN\r\n"
                             "  /N            Do not display choices and ? at end of prompt string.\r\n"
                             "  /S            Treat choice keys as case sensitive.\r\n"
                             "  /T[:]c,nn     Default choice to c after nn seconds\r\n"
                             "  text          Prompt string to display\r\n\r\n"
                             "ERRORLEVEL is set to offset of key user presses in choices.\r\n");
                return 0;
            } else {
                h_printf(herr, "CHOICE: invalid switch - /%c\r\n", s);
                return 255;
            }
            continue;
        }
        if (text[0])
            c_strlcat(text, " ", sizeof text);
        c_strlcat(text, a, sizeof text);
    }
    if (!choices[0]) {
        h_puts(herr, "CHOICE: no choices\r\n");
        return 255;
    }
    if (!casesens)
        c_strupr(choices);
    if (tdef && !casesens)
        tdef = c_toupper(tdef);
    if (tdef && !c_strchr(choices, (char)tdef)) {
        h_puts(herr, "CHOICE: Timeout default not in specified (or default) choices.\r\n");
        return 255;
    }
    h_puts(hout, text);
    if (!nolist) {
        h_puts(hout, "[");
        for (int i = 0; choices[i]; i++)
            h_printf(hout, "%s%c", i ? "," : "", choices[i]);
        h_puts(hout, "]?");
    }
    DWORD start = GetTickCount();
    for (;;) {
        int k = 0;
        if (is_console(in)) {
            DWORD wait = INFINITE;
            if (tsecs >= 0) {
                DWORD el = GetTickCount() - start;
                wait = (DWORD)tsecs * 1000 > el ? (DWORD)tsecs * 1000 - el : 0;
            }
            if (WaitForSingleObject(in, wait) == WAIT_TIMEOUT) {
                k = tdef;
            } else {
                INPUT_RECORD ir;
                DWORD got;
                if (!ReadConsoleInputA(in, &ir, 1, &got) || !got)
                    return 255;
                if (ir.EventType != KEY_EVENT || !ir.Event.KeyEvent.bKeyDown || !ir.Event.KeyEvent.uChar.AsciiChar)
                    continue;
                k = (u8)ir.Event.KeyEvent.uChar.AsciiChar;
            }
        } else {
            char c;
            DWORD got;
            if (!ReadFile(in, &c, 1, &got, NULL) || !got) {
                if (!tdef)
                    return 255;
                k = tdef;
            } else
                k = (u8)c;
        }
        if (!casesens)
            k = c_toupper(k);
        const char *p = k ? c_strchr(choices, (char)k) : NULL;
        if (p) {
            h_printf(hout, "%c\r\n", k);
            return (int)(p - choices) + 1;
        }
        if (k != '\r' && k != '\n')
            Beep(750, 50);
    }
}
