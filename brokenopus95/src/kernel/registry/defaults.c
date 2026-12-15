/*
 * Default registry contents.
 *
 * Applied on every boot after the hives are loaded, and only where something
 * is missing: a key that does not exist is created and a value that does not
 * exist is set, but nothing a user or a program changed is ever overwritten.
 * A first boot therefore gets the whole set, and a later boot repairs any
 * part of it that was deleted.
 *
 * HKLM\SOFTWARE\Microsoft\Windows NT is deliberately absent: programs use
 * its presence to decide they are on the NT family, and this is a 95-class
 * system.
 */
#include "regint.h"
#include "display.h"

#define CV     "SOFTWARE\\Microsoft\\Windows\\CurrentVersion"
#define CCS    "System\\CurrentControlSet"
#define SYSDIR "C:\\INFINITY\\SYSTEM"
#define SHELL32 SYSDIR "\\SHELL32.DLL"

static struct reg_key *K(struct reg_key *root, const char *path)
{
    struct reg_key *k;
    if (key_create(root, path, 0, &k, NULL) < 0)
        return NULL;
    return k;
}

static void dval(struct reg_key *k, const char *name, u32 type, const void *d, u32 n)
{
    if (k && !key_value(k, name))
        key_set_value(k, name, type, d, n);
}

static void dsz(struct reg_key *k, const char *name, const char *s) { dval(k, name, REG_SZ, s, strlen(s) + 1); }
static void dexp(struct reg_key *k, const char *name, const char *s) { dval(k, name, REG_EXPAND_SZ, s, strlen(s) + 1); }
static void ddw(struct reg_key *k, const char *name, u32 v) { dval(k, name, REG_DWORD, &v, 4); }
static void dbin(struct reg_key *k, const char *name, const void *d, u32 n) { dval(k, name, REG_BINARY, d, n); }

/* key with a default value */
static struct reg_key *KD(struct reg_key *root, const char *path, const char *def)
{
    struct reg_key *k = K(root, path);
    if (def)
        dsz(k, "", def);
    return k;
}

/* ------------------------------------------------------------------ shell folders */
static const char *const shell_folders[][2] = {
    { "Desktop", "C:\\INFINITY\\DESKTOP" },
    { "Programs", "C:\\INFINITY\\START MENU\\PROGRAMS" },
    { "Start Menu", "C:\\INFINITY\\START MENU" },
    { "Startup", "C:\\INFINITY\\START MENU\\PROGRAMS\\STARTUP" },
    { "Fonts", "C:\\INFINITY\\FONTS" },
    { "Personal", "C:\\MY DOCUMENTS" },
    { "Recent", "C:\\INFINITY\\RECENT" },
    { "SendTo", "C:\\INFINITY\\SENDTO" },
    { "Templates", "C:\\INFINITY\\SHELLNEW" },
    { "NetHood", "C:\\INFINITY\\NETHOOD" },
    { "PrintHood", "C:\\INFINITY\\PRINTHOOD" },
    { "Favorites", "C:\\INFINITY\\FAVORITES" },
    { "AppData", "C:\\INFINITY\\APPLICATION DATA" },
};

static void shell_folder_keys(struct reg_key *base, bool common)
{
    struct reg_key *sf = K(base, CV "\\Explorer\\Shell Folders");
    struct reg_key *usf = K(base, CV "\\Explorer\\User Shell Folders");
    for (u32 i = 0; i < ARRAY_SIZE(shell_folders); i++) {
        dsz(sf, shell_folders[i][0], shell_folders[i][1]);
        dsz(usf, shell_folders[i][0], shell_folders[i][1]);
    }
    if (common) {
        dsz(sf, "Common Desktop", "C:\\INFINITY\\DESKTOP");
        dsz(sf, "Common Programs", "C:\\INFINITY\\START MENU\\PROGRAMS");
        dsz(sf, "Common Start Menu", "C:\\INFINITY\\START MENU");
        dsz(sf, "Common Startup", "C:\\INFINITY\\START MENU\\PROGRAMS\\STARTUP");
    }
}

/* ------------------------------------------------------------------ HKLM\SOFTWARE */
static void software_defaults(struct reg_key *m)
{
    struct reg_key *k = K(m, CV);
    dsz(k, "ProductName", OS_NAME);
    dsz(k, "Version", OS_VERSION);
    dsz(k, "VersionNumber", OS_VERSION);
    dsz(k, "SubVersionNumber", "");
    dsz(k, "RegisteredOwner", "Infinity User");
    dsz(k, "RegisteredOrganization", "");
    dsz(k, "SystemRoot", "C:\\INFINITY");
    dsz(k, "ProgramFilesDir", "C:\\Program Files");
    dsz(k, "CommonFilesDir", "C:\\Program Files\\Common Files");
    dsz(k, "MediaPath", "C:\\INFINITY\\MEDIA");
    dsz(k, "DevicePath", "C:\\INFINITY\\INF");
    dsz(k, "ConfigPath", "C:\\INFINITY\\CONFIG");
    dsz(k, "WallPaperDir", "C:\\INFINITY");
    if (k && !key_value(k, "FirstInstallDateTime")) {
        u16 d, t;
        dos_now(&d, &t);
        u32 v = ((u32)d << 16) | t;
        dbin(k, "FirstInstallDateTime", &v, 4);
    }
    k = K(m, CV "\\Setup");
    dsz(k, "BootDir", "C:\\");
    dsz(k, "WinbootDir", "C:\\INFINITY");
    dsz(k, "SourcePath", "C:\\INFINITY\\SETUP");

    shell_folder_keys(m, true);
    KD(m, CV "\\Explorer\\Desktop\\NameSpace\\{645FF040-5081-101B-9F08-00AA002F954E}", "Recycle Bin");

    static const char *const apps[][3] = {
        { "JOTTER.EXE", "C:\\INFINITY\\JOTTER.EXE", "C:\\INFINITY" },
        { "DOODLE.EXE", "C:\\INFINITY\\DOODLE.EXE", "C:\\INFINITY" },
        { "QBASIC.EXE", "C:\\INFINITY\\QBASIC\\QBASIC.EXE", "C:\\INFINITY\\QBASIC" },
        { "WEB.EXE", "C:\\INFINITY\\WEB.EXE", "C:\\INFINITY" },
        { "PLAYER.EXE", "C:\\INFINITY\\PLAYER.EXE", "C:\\INFINITY" },
        { "INFPLAY.EXE", "C:\\INFINITY\\INFPLAY.EXE", "C:\\INFINITY" },
        { "REG.EXE", "C:\\INFINITY\\REG.EXE", "C:\\INFINITY" },
    };
    char path[128];
    for (u32 i = 0; i < ARRAY_SIZE(apps); i++) {
        snprintf(path, sizeof path, CV "\\App Paths\\%s", apps[i][0]);
        k = KD(m, path, apps[i][1]);
        dsz(k, "Path", apps[i][2]);
    }
    static const char *const empty[] = { "Run", "RunOnce", "RunServices", "RunServicesOnce", "Uninstall",
                                         "SharedDLLs", "Policies", "Fonts", "Controls Folder" };
    for (u32 i = 0; i < ARRAY_SIZE(empty); i++) {
        snprintf(path, sizeof path, CV "\\%s", empty[i]);
        K(m, path);
    }
    k = K(m, "SOFTWARE\\Infinity\\Infinity 95\\CurrentVersion");
    dsz(k, "ProductName", OS_NAME);
    dsz(k, "Version", OS_VERSION);
    ddw(k, "Build", 950);
}

/* ------------------------------------------------------------------ HKLM\SOFTWARE\Classes */
struct assoc {
    const char *ext;            /* NULL: no extension, only the class */
    const char *cls;
    const char *desc;
    const char *icon;
    const char *open;
    const char *edit;           /* optional Edit verb */
    const char *ctype;          /* Content Type */
};

/* classes whose second verb is not "Edit" */
static const struct { const char *cls, *verb, *label; } second_verbs[] = {
    { "basfile", "run", "&Run" },
};

static const struct assoc assocs[] = {
    { ".txt", "txtfile", "Text Document", "C:\\INFINITY\\JOTTER.EXE,0", "C:\\INFINITY\\JOTTER.EXE %1", NULL,
      "text/plain" },
    { ".ini", "txtfile", NULL, NULL, NULL, NULL, NULL },
    { ".log", "txtfile", NULL, NULL, NULL, NULL, NULL },
    { ".bmp", "Doodle.Picture", "Bitmap Image", "C:\\INFINITY\\DOODLE.EXE,0", "C:\\INFINITY\\DOODLE.EXE %1", NULL,
      "image/bmp" },
    { ".bas", "basfile", "BASIC Program", "C:\\INFINITY\\QBASIC\\QBASIC.EXE,0",
      "C:\\INFINITY\\QBASIC\\QBASIC.EXE %1", "C:\\INFINITY\\QBASIC\\QBASIC.EXE /RUN %1", NULL },
    { ".exe", "exefile", "Application", "%1", "\"%1\" %*", NULL, "application/x-msdownload" },
    { ".com", "comfile", "DOS Application", SHELL32 ",2", "\"%1\" %*", NULL, NULL },
    { ".bat", "batfile", "Batch File", SHELL32 ",2", "\"%1\" %*", "C:\\INFINITY\\JOTTER.EXE %1", NULL },
    { ".pif", "piffile", "Shortcut to DOS Program", SHELL32 ",2", "\"%1\" %*", NULL, NULL },
    { ".htm", "htmlfile", "HTML Document", "C:\\INFINITY\\WEB.EXE,0", "C:\\INFINITY\\WEB.EXE %1",
      "C:\\INFINITY\\JOTTER.EXE %1", "text/html" },
    { ".html", "htmlfile", NULL, NULL, NULL, NULL, "text/html" },
    { ".wav", "wavfile", "Wave Sound", "C:\\INFINITY\\PLAYER.EXE,0", "C:\\INFINITY\\PLAYER.EXE %1", NULL,
      "audio/wav" },
    { ".avi", "AVIFile", "Video Clip", "C:\\INFINITY\\INFPLAY.EXE,0",
      "C:\\INFINITY\\INFPLAY.EXE /play /close \"%1\"", "C:\\INFINITY\\INFPLAY.EXE \"%1\"", "video/avi" },
    { ".mpg", "mpegfile", "Movie Clip (MPEG)", "C:\\INFINITY\\INFPLAY.EXE,0",
      "C:\\INFINITY\\INFPLAY.EXE /play /close \"%1\"", "C:\\INFINITY\\INFPLAY.EXE \"%1\"", "video/mpeg" },
    { ".mpeg", "mpegfile", NULL, NULL, NULL, NULL, "video/mpeg" },
    { ".mpe", "mpegfile", NULL, NULL, NULL, NULL, "video/mpeg" },
    { ".m1v", "mpegfile", NULL, NULL, NULL, NULL, "video/mpeg" },
    { ".reg", "regfile", "Registration Entries", "C:\\INFINITY\\REG.EXE,0", "C:\\INFINITY\\REG.EXE IMPORT \"%1\"",
      "C:\\INFINITY\\JOTTER.EXE %1", NULL },
    { ".dll", "dllfile", "Application Extension", SHELL32 ",-154", NULL, NULL, NULL },
    { ".sys", "sysfile", "System File", SHELL32 ",-154", NULL, NULL, NULL },
};

static void classes_defaults(struct reg_key *m)
{
    struct reg_key *cr = K(m, "SOFTWARE\\Classes");
    if (!cr)
        return;
    char path[160];
    for (u32 i = 0; i < ARRAY_SIZE(assocs); i++) {
        const struct assoc *a = &assocs[i];
        struct reg_key *e = KD(cr, a->ext, a->cls);
        if (a->ctype)
            dsz(e, "Content Type", a->ctype);
        if (!a->desc)
            continue;
        KD(cr, a->cls, a->desc);
        snprintf(path, sizeof path, "%s\\DefaultIcon", a->cls);
        KD(cr, path, a->icon);
        if (a->open) {
            snprintf(path, sizeof path, "%s\\shell", a->cls);
            KD(cr, path, "open");
            snprintf(path, sizeof path, "%s\\shell\\open\\command", a->cls);
            KD(cr, path, a->open);
        }
        if (a->edit) {
            const char *v = "edit", *label = "&Edit";
            for (unsigned j = 0; j < sizeof second_verbs / sizeof *second_verbs; j++)
                if (!strcmp(second_verbs[j].cls, a->cls)) {
                    v = second_verbs[j].verb;
                    label = second_verbs[j].label;
                }
            snprintf(path, sizeof path, "%s\\shell\\%s", a->cls, v);
            KD(cr, path, label);
            snprintf(path, sizeof path, "%s\\shell\\%s\\command", a->cls, v);
            KD(cr, path, a->edit);
        }
    }
    struct reg_key *k = K(cr, "txtfile\\ShellNew");
    (void)k;
    k = K(cr, ".txt\\ShellNew");
    dsz(k, "NullFile", "");
    k = K(cr, "piffile");
    dsz(k, "IsShortcut", "");
    dsz(k, "NeverShowExt", "");
    KD(cr, "Folder", "Folder");
    KD(cr, "Directory", "File Folder");
    KD(cr, "Drive", "Drive");
    KD(cr, "Unknown", "Unknown file type");
    K(cr, "*");

    /* shell namespace objects */
    static const char *const clsids[][3] = {
        { "{00021400-0000-0000-C000-000000000046}", "Desktop", SHELL32 ",34" },
        { "{20D04FE0-3AEA-1069-A2D8-08002B30309D}", "My Computer", SHELL32 ",15" },
        { "{645FF040-5081-101B-9F08-00AA002F954E}", "Recycle Bin", SHELL32 ",31" },
    };
    for (u32 i = 0; i < ARRAY_SIZE(clsids); i++) {
        snprintf(path, sizeof path, "CLSID\\%s", clsids[i][0]);
        KD(cr, path, clsids[i][1]);
        snprintf(path, sizeof path, "CLSID\\%s\\DefaultIcon", clsids[i][0]);
        k = KD(cr, path, clsids[i][2]);
        if (i == 2) {
            dsz(k, "Empty", SHELL32 ",31");
            dsz(k, "Full", SHELL32 ",32");
        }
        snprintf(path, sizeof path, "CLSID\\%s\\InProcServer32", clsids[i][0]);
        k = KD(cr, path, SHELL32);
        dsz(k, "ThreadingModel", "Apartment");
    }
}

/* ------------------------------------------------------------------ HKLM\System */
static void random_guid(char *out, u32 n)
{
    u32 w[4];
    for (int i = 0; i < 4; i++) {
        u64 t = rdtsc();
        w[i] = (u32)t ^ (u32)(t >> 29) ^ (u32)ticks * 2654435761u ^ (i * 0x9E3779B9u);
        for (volatile int j = 0; j < 97 * (i + 1); j++)
            ;
    }
    w[1] = (w[1] & 0xFFFF0FFFu) | 0x00004000u;      /* version 4 */
    w[2] = (w[2] & 0x3FFFFFFFu) | 0x80000000u;      /* variant */
    snprintf(out, n, "{%08X-%04X-%04X-%04X-%04X%08X}", w[0], w[1] >> 16, w[1] & 0xFFFF, w[2] >> 16, w[2] & 0xFFFF,
             w[3]);
}

static void system_defaults(struct reg_key *m)
{
    struct reg_key *k = K(m, CCS "\\Control");
    dsz(k, "Current User", "User");
    k = K(m, CCS "\\Control\\ComputerName\\ComputerName");
    dsz(k, "ComputerName", "INFINITY95");
    k = K(m, CCS "\\Services\\VxD\\VNETSUP");
    dsz(k, "ComputerName", "INFINITY95");
    dsz(k, "Workgroup", "WORKGROUP");
    dsz(k, "Comment", "");

    /* the clock keeps local time; with no zone chosen it is treated as UTC, no daylight saving */
    k = K(m, CCS "\\Control\\TimeZoneInformation");
    u8 zero16[16];
    memset(zero16, 0, sizeof zero16);
    ddw(k, "Bias", 0);
    ddw(k, "ActiveTimeBias", 0);
    ddw(k, "StandardBias", 0);
    ddw(k, "DaylightBias", 0xFFFFFFC4u);    /* -60 */
    dsz(k, "StandardName", "Greenwich Standard Time");
    dsz(k, "DaylightName", "Greenwich Daylight Time");
    dbin(k, "StandardStart", zero16, 16);
    dbin(k, "DaylightStart", zero16, 16);

    k = K(m, CCS "\\Control\\Keyboard Layouts\\00000409");
    dsz(k, "layout file", "KBDUS.KBD");
    dsz(k, "layout text", "US");
    k = K(m, CCS "\\Control\\Nls\\Codepage");
    dsz(k, "ACP", "1252");
    dsz(k, "OEMCP", "437");
    dsz(k, "MACCP", "10000");
    k = K(m, CCS "\\Control\\Nls\\Locale");
    dsz(k, "", "00000409");
    dsz(k, "00000409", "English (United States)");

    /* Windows 95 took these from AUTOEXEC.BAT; kept here for programs that look */
    k = K(m, CCS "\\Control\\Session Manager\\Environment");
    dexp(k, "PATH", "C:\\INFINITY;C:\\INFINITY\\SYSTEM;C:\\INFINITY\\COMMAND");
    dexp(k, "TEMP", "C:\\INFINITY\\TEMP");
    dexp(k, "TMP", "C:\\INFINITY\\TEMP");
    dsz(k, "windir", "C:\\INFINITY");
    k = K(m, CCS "\\Control\\SessionManager\\KnownDLLs");
    static const char *const known[] = { "KERNEL32", "USER32", "GDI32", "ADVAPI32", "SHELL32", "COMCTL32",
                                         "COMDLG32", "MSVCRT", "OLE32", "OLEAUT32", "VERSION", "WINMM" };
    char dll[20];
    for (u32 i = 0; i < ARRAY_SIZE(known); i++) {
        snprintf(dll, sizeof dll, "%s.DLL", known[i]);
        char lower[20];
        strlcpy(lower, known[i], sizeof lower);
        for (char *p = lower; *p; p++)
            *p = tolower(*p);
        dsz(k, lower, dll);
    }
    dsz(k, "DllDirectory", SYSDIR);

    k = K(m, CCS "\\Control\\IDConfigDB");
    dsz(k, "CurrentConfig", "0001");
    dsz(k, "FriendlyName0001", "Original Configuration");
    k = K(m, CCS "\\Control\\IDConfigDB\\Hardware Profiles\\0001");
    dsz(k, "FriendlyName", "Original Configuration");
    if (k && !key_value(k, "HwProfileGuid")) {
        char g[48];
        random_guid(g, sizeof g);
        dsz(k, "HwProfileGuid", g);
    }
    u8 one = 1, nil = 0;
    k = K(m, CCS "\\Control\\FileSystem");
    dbin(k, "NameNumericTail", &one, 1);
    dbin(k, "Win31FileSystem", &nil, 1);
    K(m, CCS "\\Services\\Class");
    K(m, CCS "\\Control\\Print\\Printers");

    /* MCI drivers for the digital-video device types (WINMM reads "Driver") */
    static const char *const mci[][3] = {
        { "avivideo", "mciavi.drv", "Video for Windows (AVI)" },
        { "mpegvideo", "mcimpeg.drv", "MPEG-1 video" },
    };
    for (u32 i = 0; i < ARRAY_SIZE(mci); i++) {
        char mk[96];
        snprintf(mk, sizeof mk, CCS "\\control\\MediaResources\\mci\\%s", mci[i][0]);
        k = K(m, mk);
        dsz(k, "Driver", mci[i][1]);
        dsz(k, "Description", mci[i][2]);
        dsz(k, "FriendlyName", mci[i][2]);
    }
    /* the built-in video decompressors, listed where Video for Windows programs enumerate them */
    static const char *const vidc[][2] = {
        { "vidc.cvid", "Cinepak Codec" }, { "vidc.msvc", "Video 1" }, { "vidc.cram", "Video 1" },
        { "vidc.mrle", "RLE" }, { "vidc.yuy2", "YUY2" }, { "vidc.i420", "YUV 4:2:0" },
    };
    for (u32 i = 0; i < ARRAY_SIZE(vidc); i++) {
        char vk[96];
        snprintf(vk, sizeof vk, CCS "\\control\\MediaResources\\icm\\%s", vidc[i][0]);
        k = K(m, vk);
        dsz(k, "Driver", "msvfw32.dll");
        dsz(k, "Description", vidc[i][1]);
        dsz(k, "FriendlyName", vidc[i][1]);
    }

    /* the current hardware configuration (HKEY_CURRENT_CONFIG) */
    k = K(m, "Config\\0001\\Display\\Settings");
    char res[24], bpp[8];
    snprintf(res, sizeof res, "%u,%u", disp.width ? disp.width : 640, disp.height ? disp.height : 480);
    snprintf(bpp, sizeof bpp, "%u", disp.bpp ? disp.bpp : 8);
    dsz(k, "Resolution", res);
    dsz(k, "BitsPerPixel", bpp);
    dsz(k, "DPILogicalX", "96");
    dsz(k, "DPILogicalY", "96");
    dsz(k, "DPIPhysicalX", "96");
    dsz(k, "DPIPhysicalY", "96");
    K(m, "Config\\0001\\System\\CurrentControlSet\\Control");
    K(m, "Enum");
}

/* ------------------------------------------------------------------ HKEY_USERS\.DEFAULT */
static const char *const colors[][2] = {
    { "ActiveBorder", "192 192 192" },   { "ActiveTitle", "0 0 128" },
    { "AppWorkspace", "128 128 128" },   { "Background", "0 128 128" },
    { "ButtonDkShadow", "0 0 0" },       { "ButtonFace", "192 192 192" },
    { "ButtonHilight", "255 255 255" },  { "ButtonLight", "192 192 192" },
    { "ButtonShadow", "128 128 128" },   { "ButtonText", "0 0 0" },
    { "GrayText", "128 128 128" },       { "Hilight", "0 0 128" },
    { "HilightText", "255 255 255" },    { "InactiveBorder", "192 192 192" },
    { "InactiveTitle", "128 128 128" },  { "InactiveTitleText", "192 192 192" },
    { "InfoText", "0 0 0" },             { "InfoWindow", "255 255 225" },
    { "Menu", "192 192 192" },           { "MenuText", "0 0 0" },
    { "Scrollbar", "192 192 192" },      { "TitleText", "255 255 255" },
    { "Window", "255 255 255" },         { "WindowFrame", "0 0 0" },
    { "WindowText", "0 0 0" },
};

static const char *const sounds[][3] = {
    { "SystemStart", "Start " OS_NAME, "START.WAV" },
    { "SystemExit", "Exit " OS_NAME, "EXIT.WAV" },
    { "SystemAsterisk", "Asterisk", "ASTERISK.WAV" },
    { "SystemExclamation", "Exclamation", "EXCLAM.WAV" },
    { "SystemHand", "Critical Stop", "CRITICAL.WAV" },
    { "SystemQuestion", "Question", "QUESTION.WAV" },
    { "Default", "Default sound", "DEFAULT.WAV" },
    { "Minimize", "Minimize", "MINIMIZE.WAV" },
    { "Maximize", "Maximize", "MAXIMIZE.WAV" },
    { "RestoreUp", "Restore Up", "RESTORE.WAV" },
    { "MenuPopup", "Menu popup", "MENUPOP.WAV" },
};

static void user_defaults(struct reg_key *u)
{
    struct reg_key *k = K(u, "Control Panel\\Colors");
    for (u32 i = 0; i < ARRAY_SIZE(colors); i++)
        dsz(k, colors[i][0], colors[i][1]);

    k = K(u, "Control Panel\\Desktop");
    dsz(k, "Wallpaper", "(None)");
    dsz(k, "TileWallpaper", "0");
    dsz(k, "WallpaperStyle", "0");
    dsz(k, "Pattern", "(None)");
    dsz(k, "ScreenSaveActive", "0");
    dsz(k, "ScreenSaveTimeOut", "900");
    dsz(k, "CursorBlinkRate", "530");
    dsz(k, "DragFullWindows", "0");

    k = K(u, "Control Panel\\Cursors");
    dsz(k, "", "");
    static const char *const cursors[] = { "Arrow", "Help", "AppStarting", "Wait", "Crosshair", "IBeam", "NWPen",
                                           "No", "SizeNS", "SizeWE", "SizeNWSE", "SizeNESW", "SizeAll", "UpArrow" };
    for (u32 i = 0; i < ARRAY_SIZE(cursors); i++)
        dsz(k, cursors[i], "");

    k = K(u, "Control Panel\\Mouse");
    dsz(k, "DoubleClickSpeed", "500");
    dsz(k, "MouseSpeed", "1");
    dsz(k, "MouseThreshold1", "6");
    dsz(k, "MouseThreshold2", "10");
    dsz(k, "SwapMouseButtons", "0");
    dsz(k, "DoubleClickHeight", "4");
    dsz(k, "DoubleClickWidth", "4");

    k = K(u, "Control Panel\\Keyboard");
    dsz(k, "KeyboardDelay", "1");
    dsz(k, "KeyboardSpeed", "31");
    dsz(k, "InitialKeyboardIndicators", "0");

    k = K(u, "Control Panel\\International");
    dsz(k, "Locale", "00000409");
    dsz(k, "sLanguage", "ENU");
    dsz(k, "sCountry", "United States");
    dsz(k, "iCountry", "1");
    dsz(k, "sShortDate", "M/d/yy");
    dsz(k, "sLongDate", "dddd, MMMM dd, yyyy");
    dsz(k, "sTimeFormat", "h:mm:ss tt");
    dsz(k, "s1159", "AM");
    dsz(k, "s2359", "PM");
    dsz(k, "sDecimal", ".");
    dsz(k, "sThousand", ",");
    dsz(k, "sList", ",");
    dsz(k, "sCurrency", "$");
    dsz(k, "iMeasure", "1");

    k = K(u, "Control Panel\\Sound");
    dsz(k, "Beep", "yes");
    dsz(k, "ExtendedSounds", "yes");
    k = K(u, "Control Panel\\Appearance");
    dsz(k, "Current", "Infinity Standard");

    KD(u, "AppEvents\\Schemes", ".Current");
    KD(u, "AppEvents\\Schemes\\Names\\.Default", "Infinity Default");
    KD(u, "AppEvents\\Schemes\\Apps\\.Default", OS_NAME);
    char path[128], wav[64];
    for (u32 i = 0; i < ARRAY_SIZE(sounds); i++) {
        snprintf(path, sizeof path, "AppEvents\\EventLabels\\%s", sounds[i][0]);
        KD(u, path, sounds[i][1]);
        snprintf(wav, sizeof wav, "C:\\INFINITY\\MEDIA\\%s", sounds[i][2]);
        snprintf(path, sizeof path, "AppEvents\\Schemes\\Apps\\.Default\\%s\\.Current", sounds[i][0]);
        KD(u, path, wav);
        snprintf(path, sizeof path, "AppEvents\\Schemes\\Apps\\.Default\\%s\\.Default", sounds[i][0]);
        KD(u, path, wav);
    }

    k = K(u, "Software\\Infinity\\Shell");
    dsz(k, "Skin", "Classic");
    dsz(k, "Character", "");
    ddw(k, "ShowCharacter", 0);

    k = K(u, "Environment");
    dsz(k, "TEMP", "C:\\INFINITY\\TEMP");
    dsz(k, "TMP", "C:\\INFINITY\\TEMP");
    dsz(k, "PATH", "C:\\INFINITY;C:\\INFINITY\\SYSTEM;C:\\INFINITY\\COMMAND");

    shell_folder_keys(u, false);
    K(u, CV "\\Run");
    K(u, CV "\\RunOnce");
    K(u, CV "\\Policies\\Explorer");
    k = K(u, "Keyboard Layout\\Preload\\1");
    dsz(k, "", "00000409");
    K(u, "Keyboard Layout\\Substitutes");
    k = K(u, "Keyboard Layout\\Toggle");
    dsz(k, "Hotkey", "1");
}

/* caller holds reg_lock */
void reg_apply_defaults(void)
{
    software_defaults(reg_hklm);
    classes_defaults(reg_hklm);
    system_defaults(reg_hklm);
    struct reg_key *u = K(reg_hku, ".DEFAULT");
    if (u)
        user_defaults(u);
}
