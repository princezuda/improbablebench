/* ShellExecute(Ex), FindExecutable and file associations.
 *
 * Resolution order for a document: HKCR\.ext -> progid -> shell\<verb>\command,
 * then the [Extensions] section of WIN.INI (Windows 3.1 style "txt=notepad.exe
 * ^.txt"), then the built-in Infinity 95 handlers listed in infshell.h. */
#include "sh.h"

typedef struct {
    const char *exts; /* ";"-separated, lower case, with dots */
    const char *exe;  /* relative to the Windows directory */
    const char *args; /* before the file */
    const char *type; /* friendly type name */
    const char *progid;
} BUILTIN;

static const BUILTIN builtins[] = {
    { ".txt;.log;.ini;.inf;.diz;.me;.1st;.nfo;.csv;.bat;.cfg", "JOTTER.EXE", "", "Text Document", "txtfile" },
    { ".bmp;.png;.jpg;.jpeg;.gif;.pcx;.ico;.dib", "DOODLE.EXE", "", "Picture", "Paint.Picture" },
    { ".bas", "QBASIC\\QBASIC.EXE", "/RUN ", "QBasic Program", "QBasicFile" },
    { ".htm;.html;.url", "WEB.EXE", "", "Web Page", "htmlfile" },
};

static const struct {
    const char *ext, *type;
} typenames[] = {
    { ".exe", "Application" },          { ".com", "MS-DOS Application" }, { ".bat", "MS-DOS Batch File" },
    { ".pif", "Shortcut to MS-DOS Program" }, { ".dll", "Application Extension" }, { ".sys", "System file" },
    { ".drv", "Device driver" },         { ".lnk", "Shortcut" },            { ".hlp", "Help File" },
    { ".wav", "Wave Sound" },            { ".mid", "MIDI Sequence" },       { ".rmi", "MIDI Sequence" },
    { ".zip", "ZIP Archive" },           { ".ttf", "TrueType Font file" },  { ".fon", "Font file" },
    { ".doc", "Document" },              { ".wri", "Write Document" },      { ".rtf", "Rich Text Format" },
    { ".cpl", "Control Panel extension" }, { ".scr", "Screen Saver" },      { ".reg", "Registration Entries" },
};

BOOL is_exe_ext(LPCSTR ext)
{
    return !StrCmpIA(ext, ".exe") || !StrCmpIA(ext, ".com") || !StrCmpIA(ext, ".bat") || !StrCmpIA(ext, ".pif") ||
           !StrCmpIA(ext, ".cmd");
}

static const BUILTIN *builtin_for(LPCSTR ext)
{
    if (!ext || !*ext)
        return NULL;
    for (unsigned i = 0; i < SH_ARRAY(builtins); i++) {
        const char *p = builtins[i].exts;
        int l = lstrlenA(ext);
        while (*p) {
            const char *e = p;
            while (*e && *e != ';')
                e++;
            if (e - p == l && !StrCmpNIA(p, ext, l))
                return &builtins[i];
            p = *e ? e + 1 : e;
        }
    }
    return NULL;
}

static void builtin_exe(const BUILTIN *b, char *out)
{
    GetWindowsDirectoryA(out, MAX_PATH);
    PathAppendA(out, b->exe);
}

BOOL assoc_progid(LPCSTR ext, LPSTR progid, int n)
{
    progid[0] = 0;
    if (!ext || !*ext)
        return FALSE;
    return lr_get_string(HKEY_CLASSES_ROOT, ext, NULL, progid, n) && progid[0];
}

/* the command template for a class key (progid, "Directory", "http"...) */
static BOOL class_command(LPCSTR cls, LPCSTR verb, LPSTR cmd, int n, LPSTR used_verb)
{
    char key[MAX_PATH], def[64];
    if (!cls || !*cls)
        return FALSE;
    if (verb && *verb) {
        sh_fmt(key, sizeof key, "%s\\shell\\%s\\command", cls, verb);
        if (lr_get_string(HKEY_CLASSES_ROOT, key, NULL, cmd, n) && cmd[0]) {
            if (used_verb)
                lstrcpynA(used_verb, verb, 64);
            return TRUE;
        }
        return FALSE;
    }
    /* no verb: the class's default verb, then open, then the first verb */
    sh_fmt(key, sizeof key, "%s\\shell", cls);
    if (lr_get_string(HKEY_CLASSES_ROOT, key, NULL, def, sizeof def) && def[0] &&
        class_command(cls, def, cmd, n, used_verb))
        return TRUE;
    if (class_command(cls, "open", cmd, n, used_verb))
        return TRUE;
    HKEY k;
    if (lr_RegOpenKeyExA(HKEY_CLASSES_ROOT, key, 0, KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD cch = sizeof def;
        BOOL ok = lr_RegEnumKeyExA(k, 0, def, &cch) == ERROR_SUCCESS;
        lr_RegCloseKey(k);
        if (ok && class_command(cls, def, cmd, n, used_verb))
            return TRUE;
    }
    return FALSE;
}

/* WIN.INI [Extensions]: "txt=notepad.exe ^.txt" */
static BOOL winini_command(LPCSTR ext, LPSTR cmd, int n)
{
    char v[MAX_PATH];
    if (!ext || ext[0] != '.' || !ext[1])
        return FALSE;
    if (!GetProfileStringA("Extensions", ext + 1, "", v, sizeof v) || !v[0])
        return FALSE;
    /* replace "^.ext" with "%1" */
    char *caret = StrChrA(v, '^');
    if (caret)
        *caret = 0;
    int l = lstrlenA(v);
    while (l && v[l - 1] == ' ')
        v[--l] = 0;
    sh_fmt(cmd, n, "%s \"%%1\"", v);
    return TRUE;
}

/* verb-aware command template for a file, directory or URL; FALSE when there is no association */
BOOL assoc_command(LPCSTR file, LPCSTR verb, LPSTR cmd, int n, LPSTR progid, int np)
{
    char pid[MAX_PATH];
    cmd[0] = 0;
    if (progid && np)
        progid[0] = 0;
    BOOL isverb = verb && *verb;
    BOOL open = !isverb || !StrCmpIA(verb, "open");
    /* URL scheme */
    if (PathIsURLA(file) && !(file[1] == ':')) {
        char scheme[32];
        int i = 0;
        while (file[i] && file[i] != ':' && i < 31) {
            scheme[i] = file[i];
            i++;
        }
        scheme[i] = 0;
        if (class_command(scheme, verb, cmd, n, NULL))
            return TRUE;
        if (open && (!StrCmpIA(scheme, "http") || !StrCmpIA(scheme, "https") || !StrCmpIA(scheme, "ftp") ||
                     !StrCmpIA(scheme, "file") || !StrCmpIA(scheme, "gopher"))) {
            char exe[MAX_PATH];
            builtin_exe(&builtins[3], exe);
            sh_fmt(cmd, n, "\"%s\" \"%%1\"", exe);
            return TRUE;
        }
        return FALSE;
    }
    DWORD attrs = GetFileAttributesA(file);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        if (class_command("Directory", verb, cmd, n, NULL) || class_command("Folder", verb, cmd, n, NULL))
            return TRUE;
        if (open || !StrCmpIA(verb, "explore") || !StrCmpIA(verb, "find")) {
            char exe[MAX_PATH];
            GetWindowsDirectoryA(exe, MAX_PATH);
            PathAppendA(exe, "FILES.EXE");
            sh_fmt(cmd, n, "\"%s\" %s\"%%1\"", exe, (isverb && !StrCmpIA(verb, "explore")) ? "/E " : "");
            return TRUE;
        }
        return FALSE;
    }
    LPCSTR ext = PathFindExtensionA(file);
    if (assoc_progid(ext, pid, sizeof pid)) {
        if (progid && np)
            lstrcpynA(progid, pid, np);
        if (class_command(pid, verb, cmd, n, NULL))
            return TRUE;
    }
    /* the extension key itself may carry shell\open\command */
    if (*ext && class_command(ext, verb, cmd, n, NULL))
        return TRUE;
    if (open && winini_command(ext, cmd, n))
        return TRUE;
    const BUILTIN *b = builtin_for(ext);
    if (b && (open || !StrCmpIA(verb, "edit") || (!StrCmpIA(verb, "print") && b == &builtins[0]))) {
        char exe[MAX_PATH];
        builtin_exe(b, exe);
        if (isverb && !StrCmpIA(verb, "print"))
            sh_fmt(cmd, n, "\"%s\" /P \"%%1\"", exe);
        else
            sh_fmt(cmd, n, "\"%s\" %s\"%%1\"", exe, b->args);
        if (progid && np && !progid[0])
            lstrcpynA(progid, b->progid, np);
        return TRUE;
    }
    return FALSE;
}

BOOL assoc_type_name(LPCSTR path, DWORD attrs, LPSTR out, int n)
{
    char pid[MAX_PATH];
    out[0] = 0;
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        if (PathIsRootA(path)) {
            UINT t = GetDriveTypeA(path);
            lstrcpynA(out, t == DRIVE_REMOVABLE ? "Removable Disk" : t == DRIVE_CDROM ? "CD-ROM Disc"
                                                               : t == DRIVE_REMOTE  ? "Network Drive"
                                                                                    : "Local Disk",
                      n);
        } else
            lstrcpynA(out, "File Folder", n);
        return TRUE;
    }
    LPCSTR ext = PathFindExtensionA(path);
    if (assoc_progid(ext, pid, sizeof pid) && lr_get_string(HKEY_CLASSES_ROOT, pid, NULL, out, n) && out[0])
        return TRUE;
    const BUILTIN *b = builtin_for(ext);
    if (b) {
        lstrcpynA(out, b->type, n);
        return TRUE;
    }
    for (unsigned i = 0; i < SH_ARRAY(typenames); i++)
        if (!StrCmpIA(ext, typenames[i].ext)) {
            lstrcpynA(out, typenames[i].type, n);
            return TRUE;
        }
    if (*ext && ext[1]) {
        char up[32];
        lstrcpynA(up, ext + 1, sizeof up);
        CharUpperA(up);
        sh_fmt(out, n, "%s File", up);
    } else
        lstrcpynA(out, "File", n);
    return TRUE;
}

/* ------------------------------------------------------------------ argument substitution */
/* split lpParameters for %2..%9 */
static const char *nth_param(const char *params, int k, char *out, int n)
{
    out[0] = 0;
    if (!params)
        return out;
    const char *p = params;
    for (int i = 0;; i++) {
        while (*p == ' ')
            p++;
        if (!*p)
            return out;
        const char *s = p;
        BOOL q = FALSE;
        while (*p && (q || *p != ' ')) {
            if (*p == '"')
                q = !q;
            p++;
        }
        if (i == k) {
            int l = (int)(p - s);
            if (l >= n)
                l = n - 1;
            memcpy(out, s, l);
            out[l] = 0;
            return out;
        }
    }
}

/* expand %1 %L %* %2..%9 %I %D %% in tmpl; *used_file tells whether the file went in */
static void expand_command(const char *tmpl, const char *file, const char *params, char *out, int n, BOOL *used_file)
{
    int o = 0;
    *used_file = FALSE;
#define PUTS(s)                                                                                                      \
    do {                                                                                                             \
        for (const char *_s = (s); *_s && o < n - 1; _s++)                                                           \
            out[o++] = *_s;                                                                                          \
    } while (0)
    for (const char *p = tmpl; *p && o < n - 1; p++) {
        if (*p != '%') {
            out[o++] = *p;
            continue;
        }
        char c = p[1];
        if (!c)
            break;
        p++;
        if (c == '1' || c == 'L' || c == 'l' || c == 'S' || c == 's') {
            /* already quoted in the template? */
            BOOL quoted = o > 0 && out[o - 1] == '"';
            if (!quoted && StrChrA(file, ' ')) {
                /* an unquoted %1: a short name keeps old programs happy, else quote it */
                char sh[MAX_PATH];
                if (c == '1' && GetShortPathNameA(file, sh, MAX_PATH) && !StrChrA(sh, ' '))
                    PUTS(sh);
                else {
                    PUTS("\"");
                    PUTS(file);
                    PUTS("\"");
                }
            } else
                PUTS(file);
            *used_file = TRUE;
        } else if (c == '*') {
            if (params)
                PUTS(params);
        } else if (c >= '2' && c <= '9') {
            char arg[MAX_PATH];
            PUTS(nth_param(params, c - '2', arg, sizeof arg));
        } else if (c == 'I' || c == 'i' || c == 'D' || c == 'd') {
            /* ID list / dde: nothing to pass */
            if (o && out[o - 1] == ' ' && (p[1] == ' ' || !p[1]))
                ; /* keep spacing simple */
        } else if (c == '%')
            out[o++] = '%';
        else if (c == '~') {
            if (params)
                PUTS(params);
        } else {
            out[o++] = '%';
            if (o < n - 1)
                out[o++] = c;
        }
    }
    out[o] = 0;
#undef PUTS
}

/* the program part of a command line, unquoted */
static void command_program(const char *cmd, char *out)
{
    const char *p = cmd;
    while (*p == ' ')
        p++;
    int o = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && o < MAX_PATH - 1)
            out[o++] = *p++;
    } else
        while (*p && *p != ' ' && o < MAX_PATH - 1)
            out[o++] = *p++;
    out[o] = 0;
}

/* find a program the way CreateProcess/WinExec would, FALSE when missing */
static BOOL locate_program(const char *prog, const char *dir, char *out)
{
    char tmp[MAX_PATH];
    LPSTR fp;
    if (!prog[0])
        return FALSE;
    if (!PathIsRelativeA(prog) || StrChrA(prog, '\\')) {
        if (GetFileAttributesA(prog) != INVALID_FILE_ATTRIBUTES) {
            lstrcpyA(out, prog);
            return TRUE;
        }
        lstrcpyA(tmp, prog);
        if (!*PathFindExtensionA(tmp)) {
            lstrcatA(tmp, ".exe");
            if (GetFileAttributesA(tmp) != INVALID_FILE_ATTRIBUTES) {
                lstrcpyA(out, tmp);
                return TRUE;
            }
        }
        return FALSE;
    }
    if (dir && *dir) {
        PathCombineA(tmp, dir, prog);
        if (GetFileAttributesA(tmp) != INVALID_FILE_ATTRIBUTES) {
            lstrcpyA(out, tmp);
            return TRUE;
        }
    }
    if (SearchPathA(NULL, prog, ".exe", MAX_PATH, tmp, &fp)) {
        lstrcpyA(out, tmp);
        return TRUE;
    }
    /* App Paths */
    char key[MAX_PATH];
    lstrcpyA(tmp, prog);
    if (!*PathFindExtensionA(tmp))
        lstrcatA(tmp, ".exe");
    sh_fmt(key, sizeof key, "Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\%s", tmp);
    if (lr_get_string(HKEY_LOCAL_MACHINE, key, NULL, out, MAX_PATH) && out[0]) {
        PathUnquoteSpacesA(out);
        return GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES;
    }
    return FALSE;
}

static UINT_PTR win32_to_se(DWORD e)
{
    switch (e) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_MOD_NOT_FOUND:
        return SE_ERR_FNF;
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
        return SE_ERR_PNF;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
        return e == ERROR_SHARING_VIOLATION ? SE_ERR_SHARE : SE_ERR_ACCESSDENIED;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return SE_ERR_OOM;
    case ERROR_BAD_FORMAT:
    case ERROR_BAD_EXE_FORMAT:
        return ERROR_BAD_FORMAT;
    case ERROR_DLL_NOT_FOUND:
        return SE_ERR_DLLNOTFOUND;
    case ERROR_NO_ASSOCIATION:
        return SE_ERR_NOASSOC;
    }
    return SE_ERR_FNF;
}

static DWORD se_to_win32(UINT_PTR se)
{
    switch (se) {
    case SE_ERR_FNF:
        return ERROR_FILE_NOT_FOUND;
    case SE_ERR_PNF:
        return ERROR_PATH_NOT_FOUND;
    case SE_ERR_ACCESSDENIED:
        return ERROR_ACCESS_DENIED;
    case SE_ERR_OOM:
        return ERROR_NOT_ENOUGH_MEMORY;
    case SE_ERR_SHARE:
        return ERROR_SHARING_VIOLATION;
    case SE_ERR_NOASSOC:
        return ERROR_NO_ASSOCIATION;
    case SE_ERR_DLLNOTFOUND:
        return ERROR_DLL_NOT_FOUND;
    case ERROR_BAD_FORMAT:
        return ERROR_BAD_FORMAT;
    }
    return ERROR_FILE_NOT_FOUND;
}

/* start cmdline; returns 42 or an SE_ERR code */
static UINT_PTR launch(const char *cmdline, const char *dir, int show, HANDLE *hproc)
{
    char prog[MAX_PATH], found[MAX_PATH];
    command_program(cmdline, prog);
    if (!locate_program(prog, dir, found)) {
        SetLastError(ERROR_FILE_NOT_FOUND);
        return SE_ERR_FNF;
    }
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = (WORD)show;
    char *cl = sh_alloc(lstrlenA(cmdline) + MAX_PATH + 4);
    if (!cl)
        return SE_ERR_OOM;
    /* make sure the program part names what we found (it may have come from App Paths) */
    const char *rest = cmdline;
    while (*rest == ' ')
        rest++;
    if (*rest == '"') {
        rest++;
        while (*rest && *rest != '"')
            rest++;
        if (*rest)
            rest++;
    } else
        while (*rest && *rest != ' ')
            rest++;
    sh_fmt(cl, lstrlenA(cmdline) + MAX_PATH + 4, "\"%s\"%s", found, rest);
    const char *wd = (dir && *dir && PathIsDirectoryA(dir)) ? dir : NULL;
    BOOL ok = CreateProcessA(found, cl, NULL, NULL, FALSE, 0, NULL, wd, &si, &pi);
    DWORD err = GetLastError();
    sh_free(cl);
    if (!ok) {
        SetLastError(err);
        return win32_to_se(err);
    }
    CloseHandle(pi.hThread);
    if (hproc)
        *hproc = pi.hProcess;
    else
        CloseHandle(pi.hProcess);
    return 42;
}

static void error_box(HWND owner, const char *file, UINT_PTR code)
{
    char msg[MAX_PATH + 200];
    if (code == SE_ERR_NOASSOC)
        sh_fmt(msg, sizeof msg, "There is no program associated with '%s'.", file);
    else if (code == SE_ERR_FNF || code == SE_ERR_PNF)
        sh_fmt(msg, sizeof msg, "Cannot find the file '%s' (or one of its components). Make sure the path and "
                                "filename are correct and that all required libraries are available.", file);
    else if (code == SE_ERR_ACCESSDENIED)
        sh_fmt(msg, sizeof msg, "Access to '%s' was denied.", file);
    else
        sh_fmt(msg, sizeof msg, "Cannot open '%s' (error %u).", file, (unsigned)code);
    lr_msgbox(owner, msg, PathFindFileNameA(file), MB_OK | MB_ICONERROR);
}

static BOOL exec_core(SHELLEXECUTEINFOA *sei)
{
    char file[MAX_PATH * 2], cmd[MAX_PATH * 3], line[MAX_PATH * 4], dir[MAX_PATH];
    UINT_PTR code = SE_ERR_FNF;
    HANDLE hproc = NULL;
    const char *verb = sei->lpVerb;
    if (verb && !*verb)
        verb = NULL;
    sei->hProcess = NULL;
    dir[0] = 0;
    if (sei->lpDirectory)
        lstrcpynA(dir, sei->lpDirectory, MAX_PATH);
    file[0] = 0;
    if ((sei->fMask & SEE_MASK_IDLIST) && sei->lpIDList) {
        if (!pidl_to_path(sei->lpIDList, file)) {
            code = SE_ERR_NOASSOC;
            goto fail;
        }
    } else if (sei->lpFile)
        lstrcpynA(file, sei->lpFile, sizeof file);
    PathUnquoteSpacesA(file);
    if (!file[0]) {
        code = SE_ERR_FNF;
        goto fail;
    }
    if ((sei->fMask & SEE_MASK_DOENVSUBST) && StrChrA(file, '%')) {
        char t[MAX_PATH * 2];
        if (ExpandEnvironmentStringsA(file, t, sizeof t))
            lstrcpynA(file, t, sizeof file);
    }

    BOOL is_url = PathIsURLA(file) && file[1] != ':';
    if (!is_url) {
        /* qualify the file: the directory, the current directory, then the search path */
        char q[MAX_PATH];
        LPSTR fp;
        BOOL found = FALSE;
        if (PathIsRelativeA(file) && dir[0]) {
            PathCombineA(q, dir, file);
            if (GetFileAttributesA(q) != INVALID_FILE_ATTRIBUTES) {
                lstrcpyA(file, q);
                found = TRUE;
            }
        }
        if (!found && GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES) {
            if (GetFullPathNameA(file, MAX_PATH, q, &fp))
                lstrcpyA(file, q);
            found = TRUE;
        }
        if (!found && !StrChrA(file, '\\') && locate_program(file, dir, q)) {
            lstrcpyA(file, q);
            found = TRUE;
        }
        if (!found) {
            code = StrChrA(file, '\\') && !PathFileExistsA(file) ? SE_ERR_FNF : SE_ERR_FNF;
            /* distinguish a missing directory */
            char parent[MAX_PATH];
            lstrcpynA(parent, file, MAX_PATH);
            if (PathRemoveFileSpecA(parent) && parent[0] && !PathIsDirectoryA(parent))
                code = SE_ERR_PNF;
            goto fail;
        }
    }

    DWORD attrs = is_url ? INVALID_FILE_ATTRIBUTES : GetFileAttributesA(file);
    BOOL isdir = attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY);
    LPCSTR ext = PathFindExtensionA(file);
    BOOL open = !verb || !StrCmpIA(verb, "open");
    BOOL used = FALSE;

    if (!is_url && !isdir && is_exe_ext(ext) && open && !(sei->fMask & (SEE_MASK_CLASSNAME | SEE_MASK_CLASSKEY))) {
        /* run it */
        if (sei->lpParameters && *sei->lpParameters)
            sh_fmt(line, sizeof line, "\"%s\" %s", file, sei->lpParameters);
        else
            sh_fmt(line, sizeof line, "\"%s\"", file);
        if (!dir[0]) {
            lstrcpyA(dir, file);
            PathRemoveFileSpecA(dir);
        }
        code = launch(line, dir, sei->nShow, &hproc);
        if (code <= 32)
            goto fail;
        goto done;
    }

    BOOL have = FALSE;
    if (sei->fMask & SEE_MASK_CLASSKEY && sei->hkeyClass) {
        char k[MAX_PATH];
        sh_fmt(k, sizeof k, "shell\\%s\\command", verb ? verb : "open");
        have = lr_get_string(sei->hkeyClass, k, NULL, cmd, sizeof cmd) && cmd[0];
    } else if ((sei->fMask & SEE_MASK_CLASSNAME) && sei->lpClass)
        have = class_command(sei->lpClass, verb, cmd, sizeof cmd, NULL);
    if (!have)
        have = assoc_command(file, verb, cmd, sizeof cmd, NULL, 0);
    if (!have) {
        code = SE_ERR_NOASSOC;
        goto fail;
    }
    expand_command(cmd, file, sei->lpParameters, line, sizeof line, &used);
    if (!used) {
        int l = lstrlenA(line);
        sh_fmt(line + l, sizeof line - l, StrChrA(file, ' ') ? " \"%s\"" : " %s", file);
    }
    code = launch(line, dir, sei->nShow, &hproc);
    if (code <= 32)
        goto fail;
done:
    sei->hInstApp = (HINSTANCE)code;
    if (sei->fMask & SEE_MASK_NOCLOSEPROCESS)
        sei->hProcess = hproc;
    else if (hproc)
        CloseHandle(hproc);
    return TRUE;
fail:
    sei->hInstApp = (HINSTANCE)code;
    SetLastError(se_to_win32(code));
    if (!(sei->fMask & SEE_MASK_FLAG_NO_UI))
        error_box(sei->hwnd, file[0] ? file : "", code);
    return FALSE;
}

BOOL WINAPI ShellExecuteExA(LPSHELLEXECUTEINFOA sei)
{
    if (!sei || sei->cbSize < sizeof(SHELLEXECUTEINFOA) - sizeof(HANDLE) * 2) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    return exec_core(sei);
}

BOOL WINAPI ShellExecuteExW(LPSHELLEXECUTEINFOW sei)
{
    char verb[64], file[MAX_PATH * 2], params[MAX_PATH * 2], dir[MAX_PATH], cls[MAX_PATH];
    if (!sei) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    SHELLEXECUTEINFOA a;
    memset(&a, 0, sizeof a);
    a.cbSize = sizeof a;
    a.fMask = sei->fMask;
    a.hwnd = sei->hwnd;
    a.lpVerb = sh_w2a(sei->lpVerb, verb, sizeof verb);
    a.lpFile = sh_w2a(sei->lpFile, file, sizeof file);
    a.lpParameters = sh_w2a(sei->lpParameters, params, sizeof params);
    a.lpDirectory = sh_w2a(sei->lpDirectory, dir, sizeof dir);
    a.nShow = sei->nShow;
    a.lpIDList = sei->lpIDList;
    if (sei->fMask & SEE_MASK_CLASSNAME)
        a.lpClass = sh_w2a(sei->lpClass, cls, sizeof cls);
    a.hkeyClass = sei->hkeyClass;
    BOOL r = exec_core(&a);
    sei->hInstApp = a.hInstApp;
    sei->hProcess = a.hProcess;
    return r;
}

HINSTANCE WINAPI ShellExecuteA(HWND hwnd, LPCSTR verb, LPCSTR file, LPCSTR params, LPCSTR dir, INT show)
{
    SHELLEXECUTEINFOA sei;
    memset(&sei, 0, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.hwnd = hwnd;
    sei.lpVerb = verb;
    sei.lpFile = file;
    sei.lpParameters = params;
    sei.lpDirectory = dir;
    sei.nShow = show;
    exec_core(&sei);
    return sei.hInstApp;
}

HINSTANCE WINAPI ShellExecuteW(HWND hwnd, LPCWSTR verb, LPCWSTR file, LPCWSTR params, LPCWSTR dir, INT show)
{
    char v[64], f[MAX_PATH * 2], p[MAX_PATH * 2], d[MAX_PATH];
    return ShellExecuteA(hwnd, sh_w2a(verb, v, sizeof v), sh_w2a(file, f, sizeof f), sh_w2a(params, p, sizeof p),
                         sh_w2a(dir, d, sizeof d), show);
}


/* ------------------------------------------------------------------ FindExecutable */
HINSTANCE WINAPI FindExecutableA(LPCSTR file, LPCSTR dir, LPSTR result)
{
    char full[MAX_PATH], cmd[MAX_PATH * 2], prog[MAX_PATH], found[MAX_PATH];
    if (!result)
        return (HINSTANCE)SE_ERR_FNF;
    result[0] = 0;
    if (!file || !*file)
        return (HINSTANCE)SE_ERR_FNF;
    if (dir && *dir && PathIsRelativeA(file))
        PathCombineA(full, dir, file);
    else
        lstrcpynA(full, file, MAX_PATH);
    PathUnquoteSpacesA(full);
    if (GetFileAttributesA(full) == INVALID_FILE_ATTRIBUTES)
        return (HINSTANCE)SE_ERR_FNF;
    if (is_exe_ext(PathFindExtensionA(full))) {
        GetFullPathNameA(full, MAX_PATH, result, NULL);
        return (HINSTANCE)42;
    }
    if (!assoc_command(full, NULL, cmd, sizeof cmd, NULL, 0))
        return (HINSTANCE)SE_ERR_NOASSOC;
    command_program(cmd, prog);
    if (locate_program(prog, dir, found))
        lstrcpyA(result, found);
    else
        lstrcpyA(result, prog);
    return (HINSTANCE)42;
}

HINSTANCE WINAPI FindExecutableW(LPCWSTR file, LPCWSTR dir, LPWSTR result)
{
    char f[MAX_PATH], d[MAX_PATH], r[MAX_PATH];
    HINSTANCE h = FindExecutableA(sh_w2a(file, f, MAX_PATH), sh_w2a(dir, d, MAX_PATH), r);
    if (result)
        sh_a2w(r, result, MAX_PATH);
    return h;
}

/* WOWShellExecute / RealShellExecute are old aliases some installers look for */
HINSTANCE WINAPI RealShellExecuteA(HWND h, LPCSTR verb, LPCSTR file, LPCSTR params, LPCSTR dir, LPSTR ret, LPCSTR title,
                                   LPSTR reserved, WORD show, HANDLE *proc)
{
    SHELLEXECUTEINFOA sei;
    memset(&sei, 0, sizeof sei);
    sei.cbSize = sizeof sei;
    sei.fMask = SEE_MASK_FLAG_NO_UI | (proc ? SEE_MASK_NOCLOSEPROCESS : 0);
    sei.hwnd = h;
    sei.lpVerb = verb;
    sei.lpFile = file;
    sei.lpParameters = params;
    sei.lpDirectory = dir;
    sei.nShow = show;
    exec_core(&sei);
    if (proc)
        *proc = sei.hProcess;
    return sei.hInstApp;
}

/* ShellExec_RunDLL / OpenAs_RunDLL entry points for rundll32 */
void WINAPI OpenAs_RunDLLA(HWND h, HINSTANCE inst, LPSTR cmd, int show)
{
    ShellExecuteA(h, NULL, cmd, NULL, NULL, show);
}
void WINAPI ShellExec_RunDLLA(HWND h, HINSTANCE inst, LPSTR cmd, int show)
{
    ShellExecuteA(h, NULL, cmd, NULL, NULL, show);
}
