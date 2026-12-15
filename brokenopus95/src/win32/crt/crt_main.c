/* Application startup for Infinity 95 programs (no MinGW runtime). */
#include <windows.h>

int main(int argc, char **argv, char **envp);
int crt_split_args(char *cmd, char **argv, int max);

void mainCRTStartup(void)
{
    const char *cl = GetCommandLineA();
    int len = lstrlenA(cl) + 1;
    char *copy = (char *)HeapAlloc(GetProcessHeap(), 0, len);
    char **argv = (char **)HeapAlloc(GetProcessHeap(), 0, 65 * sizeof(char *));
    lstrcpyA(copy, cl);
    int argc = crt_split_args(copy, argv, 64);
    if (argc > 64)
        argc = 64;
    char *envp[1] = { 0 };
    ExitProcess(main(argc, argv, envp));
}
