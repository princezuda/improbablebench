/* Infinity Shell: start-up, the command dispatcher every surface posts to,
 * Ctrl+Alt+Del and the main loop. */
#include "shell.h"
#include "sys.h"

HINSTANCE g_inst;
HWND g_main, g_taskbar, g_desktop;
int g_sw, g_sh;
HFONT g_font, g_font_bold, g_font_big;

void shell_post(int cmd, const char *arg)
{
    PostMessageA(g_main, WM_SH_COMMAND, cmd, (LPARAM)(arg ? xstrdup(arg) : NULL));
}

int shell_cmd_by_name(const char *n)
{
    static const struct { const char *name; int cmd; } t[] = {
        { "run", SHCMD_RUN }, { "shutdown", SHCMD_SHUTDOWN }, { "skins", SHCMD_SKINS }, { "control", SHCMD_CONTROL },
        { "find", SHCMD_FIND }, { "help", SHCMD_HELP }, { "closeprog", SHCMD_CLOSEPROG },
        { "mycomputer", SHCMD_MYCOMPUTER }, { "deleted", SHCMD_DELETED }, { "display", SHCMD_DISPLAY },
    };
    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
        if (str_ieq(n, t[i].name))
            return t[i].cmd;
    return 0;
}

static void run_command(int cmd, char *arg)
{
    switch (cmd) {
    case SHCMD_RUN:
        run_dialog(NULL);
        break;
    case SHCMD_SHUTDOWN:
        shutdown_dialog();
        break;
    case SHCMD_CLOSEPROG:
        closeprog_dialog();
        break;
    case SHCMD_STARTMENU:
        start_toggle();
        break;
    case SHCMD_OPEN:
        if (arg)
            shell_open_path(arg, NULL, NULL);
        break;
    case SHCMD_SKINS:
    case SHCMD_DISPLAY:
        skins_dialog();
        break;
    case SHCMD_FIND:
        find_dialog();
        break;
    case SHCMD_HELP:
        help_dialog();
        break;
    case SHCMD_CONTROL:
        control_panel();
        break;
    case SHCMD_MYCOMPUTER:
        if (file_exists(FILES_EXE))
            shell_open_path(FILES_EXE, NULL, NULL);
        else
            folder_open("", "My Computer", 2);
        break;
    case SHCMD_DELETED:
        CreateDirectoryA(DELETED_DIR, NULL);
        folder_open(DELETED_DIR, "Deleted Items", 0);
        break;
    case SHCMD_FOLDER:
        if (arg)
            open_folder_path(arg);
        break;
    }
}

static LRESULT CALLBACK main_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SH_LAUNCHED:
        launch_result(h, lp);
        return 0;
    case WM_SH_SAS:
        slog("Ctrl+Alt+Del");
        closeprog_sas();
        return 0;
    case WM_SH_COMMAND:
        run_command((int)wp, (char *)lp);
        xfree((void *)lp);
        return 0;
    case WM_SH_SEARCHDONE:
        start_search_results((int)wp);
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    }
    return DefWindowProcA(h, msg, wp, lp);
}

/* Ctrl+Alt+Del arrives from the kernel, not as a key */
static DWORD WINAPI sas_thread(LPVOID p)
{
    for (;;) {
        u32 r = SYSCALL(SYS_SAS_WAIT, 1000);
        if (r == 0)
            PostMessageA(g_main, WM_SH_SAS, 0, 0);
        else if (SYSERR(r))
            Sleep(1000);
    }
    return 0;
}

static HFONT font(int h, int weight)
{
    return CreateFontA(h, 0, 0, 0, weight, 0, 0, 0, ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "MS Sans Serif");
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    g_inst = inst;
    if (FindWindowA("Shell_TrayWnd", NULL)) {
        slog("another shell is already running");
        return 0;
    }
    g_sw = GetSystemMetrics(SM_CXSCREEN);
    g_sh = GetSystemMetrics(SM_CYSCREEN);
    slog("Infinity Shell starting, screen %dx%d", g_sw, g_sh);
    g_font = font(13, FW_NORMAL);
    g_font_bold = font(13, FW_BOLD);
    g_font_big = font(20, FW_BOLD);
    gfx_init();
    icons_init();
    menu_init();
    dlgkit_init();
    search_init();
    startmenu_init();

    WNDCLASSA wc;
    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.lpszClassName = "InfShellMain";
    RegisterClassA(&wc);
    g_main = CreateWindowExA(WS_EX_TOOLWINDOW, "InfShellMain", "Infinity Shell", WS_POPUP, 0, 0, 1, 1, NULL, NULL, inst,
                             NULL);

    skins_init();
    taskbar_create();
    desktop_create();
    InfSetTaskbarWindow(g_taskbar);
    InfUserStartSystem(g_taskbar);
    character_reload();
    taskbar_repaint();

    if (!RegisterHotKey(g_taskbar, 1, MOD_WIN, 'R'))
        slog("cannot register Win+R");
    RegisterHotKey(g_taskbar, 2, MOD_WIN, 'E');
    RegisterHotKey(g_taskbar, 3, MOD_WIN, 'F');

    HANDLE t = CreateThread(NULL, 0, sas_thread, NULL, 0, NULL);
    if (t)
        CloseHandle(t);
    slog("Infinity Shell ready");
    /* the start-up sound, once per boot (not when the shell is restarted) */
    if (GetTickCount() < 90000 && file_exists("C:\\INFINITY\\SYSTEM\\WINMM.DLL")) {
        HMODULE wm = LoadLibraryA("WINMM.DLL");
        BOOL(WINAPI * play)(LPCSTR, HMODULE, DWORD) =
            wm ? (BOOL(WINAPI *)(LPCSTR, HMODULE, DWORD))GetProcAddress(wm, "PlaySoundA") : NULL;
        if (play)
            play("SystemStart", NULL, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
    }

    MSG m;
    while (GetMessageA(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageA(&m);
    }
    slog("Infinity Shell exiting");
    return 0;
}
