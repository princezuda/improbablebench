/* CRTDLL.DLL: the C runtime of the first Win32 tools. Every routine is a
 * forwarder to MSVCRT.DLL (see crtdll.exports), so a process that loads both
 * shares one heap, one descriptor table and one set of streams. Only the few
 * entries whose names or signatures differ live here. */

typedef unsigned long DWORD;
typedef int BOOL;
#define WINAPI __attribute__((stdcall))

__declspec(dllimport) int __getmainargs(int *argc, char ***argv, char ***envp, int wild, void *si);
__declspec(dllimport) DWORD WINAPI GetVersion(void);

/* CRTDLL's spelling of __getmainargs: no startup-info argument */
void __GetMainArgs(int *argc, char ***argv, char ***envp, int wild)
{
    int newmode = 0;
    __getmainargs(argc, argv, envp, wild, &newmode);
}

/* version numbers CRTDLL exported that MSVCRT has no counterpart for */
unsigned int _osmajor_dll, _osminor_dll, _osmode_dll, _osversion_dll;
unsigned int _basemajor_dll, _baseminor_dll, _baseversion_dll;
unsigned int _cpumode_dll = 1;

BOOL WINAPI DllMain(void *inst, DWORD reason, void *reserved)
{
    if (reason == 1) {
        DWORD v = GetVersion();
        _osmajor_dll = _basemajor_dll = v & 0xFF;
        _osminor_dll = _baseminor_dll = (v >> 8) & 0xFF;
        _osversion_dll = _baseversion_dll = (v >> 16) & 0xFFFF;
        _osmode_dll = 1;
    }
    return 1;
}
