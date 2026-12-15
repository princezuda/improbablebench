/* The other internal commands: CD, drive changes, ECHO, SET, PATH, PROMPT,
 * VER, DATE, TIME, EXIT, START, PAUSE, REM, TITLE, COLOR, HELP, BREAK,
 * VERIFY, CLS, LOADHIGH. */
#include "prompt.h"

/* ------------------------------------------------------------------ help */
struct helptext {
    const char *name;
    const char *text;
};

static const struct helptext helps[] = {
    { "ATTRIB", "Displays or changes file attributes." },
    { "BREAK", "Sets or clears extended CTRL+C checking.\r\n\r\nBREAK [ON | OFF]" },
    { "CALL", "Calls one batch program from another.\r\n\r\nCALL [drive:][path]filename [batch-parameters]" },
    { "CD", "Displays the name of or changes the current directory.\r\n\r\n"
            "CHDIR [/D] [drive:][path]\r\nCHDIR [..]\r\nCD [/D] [drive:][path]\r\nCD [..]\r\n\r\n"
            "  ..   Specifies that you want to change to the parent directory.\r\n"
            "  /D   Also changes the current drive.\r\n\r\n"
            "Type CD drive: to display the current directory in the specified drive.\r\n"
            "Type CD without parameters to display the current drive and directory." },
    { "CHDIR", NULL },
    { "CHOICE", "Waits for the user to choose one of a set of choices." },
    { "CLS", "Clears the screen.\r\n\r\nCLS" },
    { "COLOR", "Sets the default console foreground and background colors.\r\n\r\nCOLOR [attr]\r\n\r\n"
               "  attr  Two hex digits: the first is the background, the second the foreground.\r\n"
               "        0 Black  1 Blue  2 Green  3 Aqua  4 Red  5 Purple  6 Yellow  7 White\r\n"
               "        8 Gray   9 Light Blue  A Light Green  B Light Aqua  C Light Red\r\n"
               "        D Light Purple  E Light Yellow  F Bright White" },
    { "COPY", "Copies one or more files to another location.\r\n\r\n"
              "COPY [/A | /B] source [/A | /B] [+ source [/A | /B] [+ ...]] [destination\r\n  [/A | /B]] [/V] [/Y | /-Y]\r\n\r\n"
              "  source       Specifies the file or files to be copied.\r\n"
              "  /A           Indicates an ASCII text file.\r\n"
              "  /B           Indicates a binary file.\r\n"
              "  destination  Specifies the directory and/or filename for the new file(s).\r\n"
              "  /Y           Suppresses prompting to confirm you want to overwrite an\r\n"
              "               existing destination file.\r\n"
              "  /-Y          Causes prompting to confirm you want to overwrite an\r\n"
              "               existing destination file.\r\n\r\n"
              "To append files, specify a single file for destination, but multiple files\r\n"
              "for source (using wildcards or file1+file2+file3 format)." },
    { "DATE", "Displays or sets the date.\r\n\r\nDATE [/T | date]" },
    { "DEL", "Deletes one or more files.\r\n\r\nDEL [drive:][path]filename [/P] [/Q]\r\n"
             "ERASE [drive:][path]filename [/P] [/Q]\r\n\r\n"
             "  /P   Prompts for confirmation before deleting each file.\r\n"
             "  /Q   Does not ask before deleting all the files of a directory." },
    { "DIR", "Displays a list of files and subdirectories in a directory.\r\n\r\n"
             "DIR [drive:][path][filename] [/P] [/W] [/A[[:]attributes]]\r\n"
             "  [/O[[:]sortorder]] [/S] [/B] [/L]\r\n\r\n"
             "  /P      Pauses after each screenful of information.\r\n"
             "  /W      Uses wide list format.\r\n"
             "  /A      Displays files with specified attributes.\r\n"
             "  attributes   D  Directories   R  Read-only files\r\n"
             "               H  Hidden files  A  Files ready for archiving\r\n"
             "               S  System files  -  Prefix meaning \"not\"\r\n"
             "  /O      List by files in sorted order.\r\n"
             "  sortorder    N  By name (alphabetic)   S  By size (smallest first)\r\n"
             "               E  By extension           D  By date & time (earliest first)\r\n"
             "               G  Group directories first -  Prefix to reverse order\r\n"
             "  /S      Displays files in specified directory and all subdirectories.\r\n"
             "  /B      Uses bare format (no heading information or summary).\r\n"
             "  /L      Uses lowercase." },
    { "ECHO", "Displays messages, or turns command-echoing on or off.\r\n\r\n"
              "  ECHO [ON | OFF]\r\n  ECHO [message]\r\n  ECHO.\r\n\r\n"
              "Type ECHO without parameters to display the current echo setting." },
    { "ERASE", NULL },
    { "EXIT", "Quits the \xEC Prompt (or the current batch script with /B).\r\n\r\nEXIT [/B] [exitCode]" },
    { "FIND", "Searches for a text string in a file or files." },
    { "FOR", "Runs a specified command for each file in a set of files.\r\n\r\n"
             "FOR %variable IN (set) DO command [command-parameters]\r\n\r\n"
             "  %variable  Specifies a replaceable parameter.\r\n"
             "  (set)      Specifies a set of one or more files. Wildcards may be used.\r\n"
             "  command    Specifies the command to carry out for each file.\r\n\r\n"
             "Use %%variable instead of %variable in a batch program." },
    { "GOTO", "Directs the \xEC Prompt to a labelled line in a batch program.\r\n\r\nGOTO label" },
    { "HELP", "Provides Help information for \xEC Prompt commands.\r\n\r\nHELP [command]" },
    { "IF", "Performs conditional processing in batch programs.\r\n\r\n"
            "IF [NOT] ERRORLEVEL number command\r\n"
            "IF [NOT] [/I] string1==string2 command\r\n"
            "IF [NOT] EXIST filename command\r\n"
            "IF [NOT] DEFINED variable command\r\n\r\n"
            "  NOT               Carries out the command only if the condition is false.\r\n"
            "  ERRORLEVEL number True if the last program run returned an exit code equal\r\n"
            "                    to or greater than the number specified.\r\n"
            "  string1==string2  True if the specified text strings match.\r\n"
            "  EXIST filename    True if the specified filename exists.\r\n"
            "  /I                Compares the strings without regard to case." },
    { "LOADHIGH", "Loads a program into the upper memory area.\r\n\r\nLOADHIGH [drive:][path]filename [parameters]" },
    { "LH", NULL },
    { "MD", "Creates a directory.\r\n\r\nMKDIR [drive:]path\r\nMD [drive:]path" },
    { "MKDIR", NULL },
    { "MEM", "Displays the amount of used and free memory in your system." },
    { "MORE", "Displays output one screen at a time." },
    { "MOVE", "Moves files and renames files and directories.\r\n\r\n"
              "MOVE [/Y | /-Y] [drive:][path]filename1[,...] destination\r\n"
              "MOVE [/Y | /-Y] [drive:][path]dirname1 dirname2" },
    { "PATH", "Displays or sets a search path for executable files.\r\n\r\n"
              "PATH [[drive:]path[;...]]\r\nPATH ;\r\n\r\n"
              "Type PATH ; to clear all search-path settings.\r\n"
              "Type PATH without parameters to display the current path." },
    { "PAUSE", "Suspends processing of a batch program and displays the message\r\n"
               "    Press any key to continue . . ." },
    { "PROMPT", "Changes the command prompt.\r\n\r\nPROMPT [text]\r\n\r\n"
                "  $Q = (equal sign)            $T Current time\r\n"
                "  $D Current date              $P Current drive and path\r\n"
                "  $V Infinity 95 version       $N Current drive\r\n"
                "  $G > (greater-than sign)     $L < (less-than sign)\r\n"
                "  $B | (pipe)                  $_ Carriage return and linefeed\r\n"
                "  $E Escape code (ASCII 27)    $H Backspace\r\n"
                "  $$ $ (dollar sign)" },
    { "RD", "Removes (deletes) a directory.\r\n\r\nRMDIR [/S] [/Q] [drive:]path\r\nRD [/S] [/Q] [drive:]path\r\n\r\n"
            "  /S   Removes the directory and everything in it.\r\n"
            "  /Q   Does not ask before removing a tree with /S." },
    { "RMDIR", NULL },
    { "REM", "Records comments (remarks) in a batch file.\r\n\r\nREM [comment]" },
    { "REN", "Renames a file or files.\r\n\r\nRENAME [drive:][path]filename1 filename2\r\n"
             "REN [drive:][path]filename1 filename2\r\n\r\n"
             "Note that you cannot specify a new drive or path for your destination file." },
    { "RENAME", NULL },
    { "SET", "Displays, sets, or removes environment variables.\r\n\r\n"
             "SET [variable=[string]]\r\nSET /P variable=[promptString]\r\n\r\n"
             "Type SET without parameters to display the current environment variables." },
    { "SHIFT", "Changes the position of replaceable parameters in a batch file.\r\n\r\nSHIFT" },
    { "SORT", "Reads input, sorts data, and writes the results." },
    { "START", "Starts a program or opens a document without waiting for it.\r\n\r\n"
               "START [\"title\"] [/W] [/MIN] [/MAX] program-or-document [parameters]\r\n\r\n"
               "  /W   Waits for the program to finish." },
    { "TIME", "Displays or sets the system time.\r\n\r\nTIME [/T | time]" },
    { "TITLE", "Sets the window title of the console.\r\n\r\nTITLE [string]" },
    { "TREE", "Graphically displays the folder structure of a drive or path." },
    { "TRUENAME", "Displays the full (short) name of a file or directory.\r\n\r\nTRUENAME [path]" },
    { "TYPE", "Displays the contents of a text file.\r\n\r\nTYPE [drive:][path]filename" },
    { "VER", "Displays the Infinity 95 version.\r\n\r\nVER" },
    { "VERIFY", "Tells the file system whether to verify that files are written correctly.\r\n\r\nVERIFY [ON | OFF]" },
    { "VOL", "Displays the disk volume label and serial number.\r\n\r\nVOL [drive:]" },
    { "XCOPY", "Copies files and directory trees." },
    { NULL, NULL },
};

int help_switch(const char *a)
{
    const char *s = c_skipws(a);
    return s[0] == '/' && s[1] == '?';
}

static const struct helptext *find_help(const char *cmd)
{
    for (int i = 0; helps[i].name; i++)
        if (!c_stricmp(helps[i].name, cmd)) {
            int k = i;
            while (!helps[k].text)
                k--;        /* an alias: use the entry before it */
            return &helps[k];
        }
    return NULL;
}

void show_help(const char *cmd)
{
    const struct helptext *h = find_help(cmd);
    if (h)
        outf("%s\r\n", h->text);
    else
        outf("This command is not supported by the help utility.\r\n");
}

int cmd_help(char *a)
{
    char w[64];
    next_word(a, w, sizeof w);
    if (w[0] && w[0] != '/') {
        char full[MAX_PATH];
        /* a utility knows its own /? */
        if (!find_help(w) && find_program(w, full) == 1) {
            char cl[MAX_PATH + 8];
            rtl_snprintf(cl, sizeof cl, "%s /?", w);
            return run_line(cl);
        }
        const struct helptext *h = find_help(w);
        if (h && h->text && !c_strchr(h->text, '\n')) {
            /* external utilities describe themselves in more detail */
            char cl[MAX_PATH + 8];
            rtl_snprintf(cl, sizeof cl, "%s /?", w);
            if (find_program(w, full) == 1)
                return run_line(cl);
        }
        show_help(w);
        return 0;
    }
    out("For more information on a specific command, type HELP command-name\r\n");
    for (int i = 0; helps[i].name; i++) {
        if (!helps[i].text)
            continue;
        char first[80];
        int k = 0;
        for (const char *t = helps[i].text; *t && *t != '\r' && k < 79; t++)
            first[k++] = *t;
        first[k] = 0;
        outf("%-9s%s\r\n", helps[i].name, first);
    }
    return 0;
}

/* ------------------------------------------------------------------ directories */
void cwd_of(char drive, char *out)
{
    char cur[MAX_PATH];
    GetCurrentDirectoryA(sizeof cur, cur);
    if (c_toupper(drive) == c_toupper(cur[0]))
        c_strlcpy(out, cur, MAX_PATH);
    else
        c_strlcpy(out, g_dcwd[c_toupper(drive) - 'A'], MAX_PATH);
}

int set_cwd(const char *path)
{
    if (!SetCurrentDirectoryA(path))
        return -1;
    c_strlcpy(g_dcwd[c_toupper(path[0]) - 'A'], path, MAX_PATH);
    return 0;
}

static int drive_ok(char d)
{
    d = (char)c_toupper(d);
    return d >= 'A' && d <= 'Z' && (GetLogicalDrives() & (1u << (d - 'A')));
}

int cmd_drive(char d)
{
    d = (char)c_toupper(d);
    if (!drive_ok(d)) {
        errf("Invalid drive specification\r\n");
        return 1;
    }
    char cur[MAX_PATH];
    GetCurrentDirectoryA(sizeof cur, cur);
    c_strlcpy(g_dcwd[c_toupper(cur[0]) - 'A'], cur, MAX_PATH);
    char *target = g_dcwd[d - 'A'];
    if (!is_dir(target))
        rtl_snprintf(target, MAX_PATH, "%c:\\", d);
    while (set_cwd(target) < 0) {
        /* a floppy drive with no disk: DOS's critical error question */
        DWORD e = GetLastError();
        char root[4] = { d, ':', '\\', 0 };
        if (GetDriveTypeA(root) == DRIVE_REMOVABLE && (e == ERROR_NOT_READY || e == 1785 || e == ERROR_WRONG_DISK)) {
            outf("\r\n%s reading drive %c\r\n", e == ERROR_NOT_READY ? "Not ready" : "General failure", d);
            if (ask_yn("Abort, Retry, Fail?", "ARF") == 'R') {
                rtl_snprintf(target, MAX_PATH, "%c:\\", d);
                continue;
            }
            return 1;
        }
        errf("Drive %c: is not ready\r\n", d);
        return 1;
    }
    return 0;
}

int cmd_cd(char *a)
{
    if (help_switch(a)) {
        show_help("CD");
        return 0;
    }
    char arg[MAX_PATH];
    char *s = c_skipws(a);
    int change_drive = 0;
    if (s[0] == '/' && c_toupper((u8)s[1]) == 'D' && (s[2] == ' ' || s[2] == '\t' || !s[2])) {
        change_drive = 1;
        s = c_skipws(s + 2);
    }
    /* the rest of the line is the path: spaces allowed, quotes removed */
    int k = 0;
    for (; *s && k < MAX_PATH - 1; s++)
        if (*s != '"')
            arg[k++] = *s;
    arg[k] = 0;
    c_rtrim(arg);
    char cur[MAX_PATH];
    GetCurrentDirectoryA(sizeof cur, cur);
    if (!arg[0]) {
        outf("%s\r\n", cur);
        return 0;
    }
    if (c_isalpha(arg[0]) && arg[1] == ':' && !arg[2]) {
        if (!drive_ok(arg[0])) {
            errf("Invalid drive specification\r\n");
            return 1;
        }
        char d[MAX_PATH];
        cwd_of(arg[0], d);
        outf("%s\r\n", d);
        return 0;
    }
    char full[MAX_PATH];
    full_path(arg, full);
    if (!drive_ok(full[0])) {
        errf("Invalid drive specification\r\n");
        return 1;
    }
    if (!is_dir(full)) {
        errf("Invalid directory\r\n");
        return 1;
    }
    if (c_toupper(full[0]) == c_toupper(cur[0]) || change_drive) {
        if (set_cwd(full) < 0) {
            errf("Invalid directory\r\n");
            return 1;
        }
    } else {
        c_strlcpy(g_dcwd[c_toupper(full[0]) - 'A'], full, MAX_PATH);
    }
    return 0;
}

/* ------------------------------------------------------------------ ECHO, SET, PATH, PROMPT */
int cmd_echo(char *a)
{
    char c = a[0];
    if (!c || c == ' ' || c == '\t') {
        char *s = c_skipws(a);
        char w[8];
        char t[LINE_MAX_P];
        c_strlcpy(t, s, sizeof t);
        c_rtrim(t);
        if (!t[0]) {
            outf("ECHO is %s\r\n", g_echo ? "on" : "off");
            return 0;
        }
        next_word(t, w, sizeof w);
        if (!c_stricmp(t, "ON")) {
            g_echo = 1;
            return 0;
        }
        if (!c_stricmp(t, "OFF")) {
            g_echo = 0;
            return 0;
        }
        if (!c_strcmp(t, "/?")) {
            show_help("ECHO");
            return 0;
        }
        outf("%s\r\n", s);
        return 0;
    }
    /* ECHO. ECHO, ECHO: and friends print the rest, even when empty */
    outf("%s\r\n", a + 1);
    return 0;
}

static void env_list(const char *prefix)
{
    const char *e = GetEnvironmentStringsA();
    int pl = prefix ? (int)strlen(prefix) : 0;
    int any = 0;
    for (; e && *e; e += strlen(e) + 1) {
        if (*e == '=')
            continue;
        if (pl && c_strnicmp(e, prefix, pl))
            continue;
        outf("%s\r\n", e);
        any = 1;
    }
    if (pl && !any)
        errf("Environment variable %s not defined\r\n", prefix);
}

int cmd_set(char *a)
{
    if (help_switch(a)) {
        show_help("SET");
        return 0;
    }
    char *s = c_skipws(a);
    int ask = 0;
    if (s[0] == '/' && c_toupper((u8)s[1]) == 'P' && s[2] == ' ') {
        ask = 1;
        s = c_skipws(s + 2);
    }
    char t[LINE_MAX_P];
    c_strlcpy(t, s, sizeof t);
    /* SET "name=value" */
    int l = (int)strlen(t);
    if (t[0] == '"' && l > 1 && t[l - 1] == '"') {
        memmove(t, t + 1, l - 2);
        t[l - 2] = 0;
    }
    char *eq = c_strchr(t, '=');
    if (!eq) {
        c_rtrim(t);
        env_list(t[0] ? t : NULL);
        return 0;
    }
    *eq = 0;
    char *name = t;
    c_rtrim(name);
    if (!name[0]) {
        errf("Syntax error\r\n");
        return 1;
    }
    c_strupr(name);
    const char *val = eq + 1;
    char input[LINE_MAX_P];
    if (ask) {
        out(val);
        DWORD got = 0;
        input[0] = 0;
        if (ReadFile(g_in, input, sizeof input - 1, &got, NULL)) {
            input[got] = 0;
            char *nl = c_strchr(input, '\r');
            if (nl)
                *nl = 0;
            nl = c_strchr(input, '\n');
            if (nl)
                *nl = 0;
        }
        val = input;
    }
    SetEnvironmentVariableA(name, val[0] ? val : NULL);
    return 0;
}

int cmd_path(char *a)
{
    if (help_switch(a)) {
        show_help("PATH");
        return 0;
    }
    char *s = c_skipws(a);
    if (*s == '=')
        s = c_skipws(s + 1);
    char t[LINE_MAX_P];
    c_strlcpy(t, s, sizeof t);
    c_rtrim(t);
    if (!t[0]) {
        char p[2048];
        if (GetEnvironmentVariableA("PATH", p, sizeof p) && p[0])
            outf("PATH=%s\r\n", p);
        else
            out("No Path\r\n");
        return 0;
    }
    if (!c_strcmp(t, ";")) {
        SetEnvironmentVariableA("PATH", NULL);
        return 0;
    }
    c_strupr(t);
    SetEnvironmentVariableA("PATH", t);
    return 0;
}

int cmd_prompt(char *a)
{
    if (help_switch(a)) {
        show_help("PROMPT");
        return 0;
    }
    char *s = c_skipws(a);
    if (*s == '=')
        s = c_skipws(s + 1);
    char t[256];
    c_strlcpy(t, s, sizeof t);
    c_rtrim(t);
    SetEnvironmentVariableA("PROMPT", t[0] ? t : "$p$g");
    return 0;
}

int cmd_ver(char *a)
{
    outf("\r\nInfinity 95 [Version %s]\r\n\r\n", PROMPT_VERSION);
    return 0;
}

/* ------------------------------------------------------------------ DATE, TIME */
static const char *day_names[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };

static int read_answer(char *buf, int n)
{
    DWORD got = 0;
    buf[0] = 0;
    if (!ReadFile(g_in, buf, n - 1, &got, NULL))
        return -1;
    buf[got] = 0;
    char *e = c_strchr(buf, '\r');
    if (e)
        *e = 0;
    e = c_strchr(buf, '\n');
    if (e)
        *e = 0;
    c_rtrim(buf);
    return (int)strlen(buf);
}

/* "mm-dd-yy", "mm/dd/yyyy", "mm.dd.yy" */
static int parse_date(const char *s, SYSTEMTIME *st)
{
    int v[3] = { 0, 0, 0 }, n = 0;
    for (const char *p = s; *p && n < 3;) {
        if (!c_isdigit(*p))
            return -1;
        while (c_isdigit(*p))
            v[n] = v[n] * 10 + (*p++ - '0');
        n++;
        if (*p == '-' || *p == '/' || *p == '.')
            p++;
        else if (*p)
            return -1;
    }
    if (n != 3 || v[0] < 1 || v[0] > 12 || v[1] < 1 || v[1] > 31)
        return -1;
    if (v[2] < 80)
        v[2] += 2000;
    else if (v[2] < 100)
        v[2] += 1900;
    if (v[2] < 1980 || v[2] > 2099)
        return -1;
    st->wMonth = v[0];
    st->wDay = v[1];
    st->wYear = v[2];
    return 0;
}

static int parse_time(const char *s, SYSTEMTIME *st)
{
    int v[4] = { 0, 0, 0, 0 }, n = 0;
    const char *p = s;
    while (*p && n < 4) {
        if (!c_isdigit(*p))
            break;
        while (c_isdigit(*p))
            v[n] = v[n] * 10 + (*p++ - '0');
        n++;
        if (*p == ':' || *p == '.')
            p++;
        else
            break;
    }
    p = c_skipws(p);
    char ap = (char)c_toupper((u8)*p);
    if (ap == 'P' && v[0] < 12)
        v[0] += 12;
    if (ap == 'A' && v[0] == 12)
        v[0] = 0;
    if (!n || v[0] > 23 || v[1] > 59 || v[2] > 59 || v[3] > 99)
        return -1;
    st->wHour = v[0];
    st->wMinute = v[1];
    st->wSecond = v[2];
    st->wMilliseconds = v[3] * 10;
    return 0;
}

int cmd_date(char *a)
{
    if (help_switch(a)) {
        show_help("DATE");
        return 0;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    char *s = c_skipws(a);
    char t[64];
    c_strlcpy(t, s, sizeof t);
    c_rtrim(t);
    if (!c_stricmp(t, "/T")) {
        outf("%s %02d-%02d-%04d\r\n", day_names[st.wDayOfWeek % 7], st.wMonth, st.wDay, st.wYear);
        return 0;
    }
    if (!t[0]) {
        outf("Current date is %s %02d-%02d-%04d\r\n", day_names[st.wDayOfWeek % 7], st.wMonth, st.wDay, st.wYear);
        for (;;) {
            out("Enter new date (mm-dd-yy): ");
            if (read_answer(t, sizeof t) <= 0)
                return 0;
            if (parse_date(t, &st) == 0)
                break;
            out("Invalid date\r\n");
        }
    } else if (parse_date(t, &st) < 0) {
        out("Invalid date\r\n");
        return 1;
    }
    SetLocalTime(&st);
    return 0;
}

int cmd_time(char *a)
{
    if (help_switch(a)) {
        show_help("TIME");
        return 0;
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    char *s = c_skipws(a);
    char t[64];
    c_strlcpy(t, s, sizeof t);
    c_rtrim(t);
    int h12 = st.wHour % 12 ? st.wHour % 12 : 12;
    if (!c_stricmp(t, "/T")) {
        outf("%2d:%02d%c\r\n", h12, st.wMinute, st.wHour < 12 ? 'a' : 'p');
        return 0;
    }
    if (!t[0]) {
        outf("Current time is %2d:%02d:%02d.%02d%c\r\n", h12, st.wMinute, st.wSecond, st.wMilliseconds / 10,
             st.wHour < 12 ? 'a' : 'p');
        for (;;) {
            out("Enter new time: ");
            if (read_answer(t, sizeof t) <= 0)
                return 0;
            if (parse_time(t, &st) == 0)
                break;
            out("Invalid time\r\n");
        }
    } else if (parse_time(t, &st) < 0) {
        out("Invalid time\r\n");
        return 1;
    }
    SetLocalTime(&st);
    return 0;
}

/* ------------------------------------------------------------------ EXIT, START */
int cmd_exit(char *a)
{
    char *s = c_skipws(a);
    if (s[0] == '/' && c_toupper((u8)s[1]) == 'B') {
        s = c_skipws(s + 2);
        if (*s)
            g_errorlevel = (int)c_atol(s);
        if (g_batch)
            g_batch->pc = g_batch->nlines;
        else
            g_exit = 1;
        return 0;
    }
    if (*s)
        g_errorlevel = (int)c_atol(s);
    g_exit = 1;
    return 0;
}

typedef LONG(WINAPI *REGOPEN)(HKEY, LPCSTR, DWORD, REGSAM, PHKEY);
typedef LONG(WINAPI *REGQUERY)(HKEY, LPCSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD);
typedef LONG(WINAPI *REGCLOSE)(HKEY);

/* the "open" command for a document, from HKEY_CLASSES_ROOT, if ADVAPI32 is there */
static int association(const char *doc, char *cmd, int n)
{
    HMODULE adv = LoadLibraryA("ADVAPI32.DLL");
    if (!adv)
        return -1;
    REGOPEN ropen = (REGOPEN)GetProcAddress(adv, "RegOpenKeyExA");
    REGQUERY rquery = (REGQUERY)GetProcAddress(adv, "RegQueryValueExA");
    REGCLOSE rclose = (REGCLOSE)GetProcAddress(adv, "RegCloseKey");
    if (!ropen || !rquery || !rclose)
        return -1;
    const char *ext = c_strrchr(base_name(doc), '.');
    if (!ext)
        return -1;
    HKEY k;
    char progid[128], key[256], tmpl[512];
    DWORD type, sz = sizeof progid;
    if (ropen(HKEY_CLASSES_ROOT, ext, 0, KEY_READ, &k) != ERROR_SUCCESS)
        return -1;
    LONG r = rquery(k, NULL, NULL, &type, (LPBYTE)progid, &sz);
    rclose(k);
    if (r != ERROR_SUCCESS || !progid[0])
        return -1;
    rtl_snprintf(key, sizeof key, "%s\\shell\\open\\command", progid);
    if (ropen(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &k) != ERROR_SUCCESS)
        return -1;
    sz = sizeof tmpl;
    r = rquery(k, NULL, NULL, &type, (LPBYTE)tmpl, &sz);
    rclose(k);
    if (r != ERROR_SUCCESS || !tmpl[0])
        return -1;
    /* put the document where %1 is, or at the end */
    int o = 0, used = 0;
    for (const char *p = tmpl; *p && o < n - 1; p++) {
        if (p[0] == '%' && (p[1] == '1' || p[1] == 'L' || p[1] == 'l')) {
            for (const char *d = doc; *d && o < n - 1; d++)
                cmd[o++] = *d;
            p++;
            used = 1;
            continue;
        }
        cmd[o++] = *p;
    }
    cmd[o] = 0;
    if (!used)
        rtl_snprintf(cmd + o, n - o, " \"%s\"", doc);
    return 0;
}

int cmd_start(char *a)
{
    if (help_switch(a)) {
        show_help("START");
        return 0;
    }
    char *s = c_skipws(a);
    int wait = 0;
    char title[128] = "";
    for (;;) {
        s = c_skipws(s);
        if (*s == '"' && !title[0]) {
            /* a quoted first argument is the window title, as in cmd.exe */
            char *e = c_strchr(s + 1, '"');
            if (e && *c_skipws(e + 1)) {
                c_strlcpy(title, s + 1, (int)(e - s));
                s = e + 1;
                if (!title[0])
                    c_strcpy(title, " ");
                continue;
            }
        }
        if (*s != '/')
            break;
        char w[32];
        char *n = next_word(s, w, sizeof w);
        if (!c_stricmp(w, "/W") || !c_stricmp(w, "/WAIT"))
            wait = 1;
        s = n;
    }
    if (!*s) {
        /* START alone: a new prompt */
        STARTUPINFOA si;
        PROCESS_INFORMATION pi;
        memset(&si, 0, sizeof si);
        si.cb = sizeof si;
        char cl[MAX_PATH + 8];
        c_strcpy(cl, "PROMPT.EXE");
        if (CreateProcessA(g_exe, cl, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, (LPVOID)GetEnvironmentStringsA(), NULL,
                           &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        return 0;
    }
    char word[MAX_PATH], full[MAX_PATH];
    char *rest = next_word(s, word, sizeof word);
    rest = c_skipws(rest);
    int f = is_internal(s) ? 0 : find_program(word, full);
    if (is_internal(s) || (f == 1 && ((int)strlen(full) > 4 && !c_stricmp(full + strlen(full) - 4, ".BAT")))) {
        char cl[LINE_MAX_P];
        rtl_snprintf(cl, sizeof cl, "/C %s", s);
        return run_program(g_exe, "PROMPT.EXE", cl, wait, 1);
    }
    if (f == 1)
        return run_program(full, word, rest, wait, 1);
    /* a document or a folder */
    char doc[MAX_PATH];
    full_path(word, doc);
    if (GetFileAttributesA(doc) != INVALID_FILE_ATTRIBUTES) {
        char cmd[LINE_MAX_P];
        if (association(doc, cmd, sizeof cmd) == 0) {
            char prog[MAX_PATH], pfull[MAX_PATH];
            char *pargs = next_word(cmd, prog, sizeof prog);
            if (find_program(prog, pfull) == 1 || file_exists(prog)) {
                if (!pfull[0] || find_program(prog, pfull) != 1)
                    c_strlcpy(pfull, prog, sizeof pfull);
                return run_program(pfull, prog, c_skipws(pargs), wait, 0);
            }
        }
        errf("No program is associated with %s\r\n", doc);
        return 1;
    }
    errf("Cannot find the file %s (or one of its components)\r\n", word);
    g_errorlevel = 9009;
    return 1;
}

/* ------------------------------------------------------------------ small ones */
int cmd_pause(char *a)
{
    pause_key();
    return 0;
}

int cmd_rem(char *a) { return 0; }

int cmd_title(char *a)
{
    char t[128];
    c_strlcpy(t, c_skipws(a), sizeof t);
    c_rtrim(t);
    SetConsoleTitleA(t);
    return 0;
}

static int hexval(char c)
{
    c = (char)c_toupper((u8)c);
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int cmd_color(char *a)
{
    if (help_switch(a)) {
        show_help("COLOR");
        return 0;
    }
    char *s = c_skipws(a);
    int attr = 0x07;
    if (*s) {
        int hi = hexval(s[0]), lo = s[1] ? hexval(s[1]) : -1;
        if (s[1] && s[1] != ' ' && lo < 0)
            hi = -1;
        if (hi < 0) {
            show_help("COLOR");
            g_errorlevel = 1;
            return 1;
        }
        attr = lo < 0 ? hi : (hi << 4) | lo;
        if ((attr >> 4) == (attr & 15)) {
            g_errorlevel = 1;   /* same foreground and background: refused */
            return 1;
        }
    }
    CONSOLE_SCREEN_BUFFER_INFO bi;
    HANDLE h = g_out;
    if (!GetConsoleScreenBufferInfo(h, &bi)) {
        h = CreateFileA("CONOUT$", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (!GetConsoleScreenBufferInfo(h, &bi))
            return 1;
    }
    COORD z = { 0, 0 };
    DWORD n;
    FillConsoleOutputAttribute(h, (WORD)attr, bi.dwSize.X * bi.dwSize.Y, z, &n);
    SetConsoleTextAttribute(h, (WORD)attr);
    g_errorlevel = 0;
    return 0;
}

int cmd_break(char *a)
{
    char *s = c_skipws(a);
    if (!*s)
        outf("BREAK is %s\r\n", g_breakon ? "on" : "off");
    else if (!c_stricmp(s, "ON"))
        g_breakon = 1;
    else if (!c_stricmp(s, "OFF"))
        g_breakon = 0;
    else
        errf("Must specify ON or OFF\r\n");
    return 0;
}

int cmd_verify(char *a)
{
    char *s = c_skipws(a);
    if (!*s)
        outf("VERIFY is %s\r\n", g_verify ? "on" : "off");
    else if (!c_stricmp(s, "ON"))
        g_verify = 1;
    else if (!c_stricmp(s, "OFF"))
        g_verify = 0;
    else
        errf("Must specify ON or OFF\r\n");
    return 0;
}

int cmd_cls(char *a)
{
    CONSOLE_SCREEN_BUFFER_INFO bi;
    if (!GetConsoleScreenBufferInfo(g_out, &bi)) {
        out("\x0c");        /* redirected: a form feed, as cmd.exe writes */
        return 0;
    }
    COORD z = { 0, 0 };
    DWORD n;
    FillConsoleOutputCharacterA(g_out, ' ', bi.dwSize.X * bi.dwSize.Y, z, &n);
    FillConsoleOutputAttribute(g_out, bi.wAttributes, bi.dwSize.X * bi.dwSize.Y, z, &n);
    SetConsoleCursorPosition(g_out, z);
    SMALL_RECT w = { 0, 0, (SHORT)(bi.srWindow.Right - bi.srWindow.Left),
                     (SHORT)(bi.srWindow.Bottom - bi.srWindow.Top) };
    SetConsoleWindowInfo(g_out, TRUE, &w);
    return 0;
}

int cmd_lh(char *a)
{
    char *s = c_skipws(a);
    /* LOADHIGH /L:1,... program: the switches mean nothing here */
    while (*s == '/') {
        char w[64];
        s = c_skipws(next_word(s, w, sizeof w));
    }
    if (!*s)
        return 0;
    return exec_command(s);
}
