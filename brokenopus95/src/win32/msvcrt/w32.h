/* The slice of the Win32 API the C runtime uses, declared here rather than
 * through <windows.h>: the MinGW headers drag in their own C library
 * declarations, which would collide with the definitions this DLL provides. */
#ifndef CRT_W32_H
#define CRT_W32_H

#define WINAPI __attribute__((stdcall))
#define W32IMP __declspec(dllimport)

typedef int BOOL;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef unsigned long DWORD;
typedef long LONG;
typedef unsigned int UINT;
typedef void *HANDLE;
typedef void *HMODULE;
typedef void *FARPROC;
typedef unsigned short WCHAR;
typedef DWORD *LPDWORD;
typedef unsigned long ULONG_PTR;
typedef unsigned long SIZE_T;
typedef long long LONGLONG;

#define TRUE 1
#define FALSE 0
#define INVALID_HANDLE_VALUE ((HANDLE)(long)-1)
#define MAX_PATH 260

#define STD_INPUT_HANDLE ((DWORD)-10)
#define STD_OUTPUT_HANDLE ((DWORD)-11)
#define STD_ERROR_HANDLE ((DWORD)-12)

#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define CREATE_NEW 1
#define CREATE_ALWAYS 2
#define OPEN_EXISTING 3
#define OPEN_ALWAYS 4
#define TRUNCATE_EXISTING 5
#define FILE_ATTRIBUTE_READONLY 0x01
#define FILE_ATTRIBUTE_HIDDEN 0x02
#define FILE_ATTRIBUTE_SYSTEM 0x04
#define FILE_ATTRIBUTE_DIRECTORY 0x10
#define FILE_ATTRIBUTE_ARCHIVE 0x20
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_ATTRIBUTE_TEMPORARY 0x100
#define FILE_FLAG_RANDOM_ACCESS 0x10000000
#define FILE_FLAG_SEQUENTIAL_SCAN 0x08000000
#define FILE_FLAG_DELETE_ON_CLOSE 0x04000000
#define FILE_BEGIN 0
#define FILE_CURRENT 1
#define FILE_END 2
#define FILE_TYPE_UNKNOWN 0
#define FILE_TYPE_DISK 1
#define FILE_TYPE_CHAR 2
#define FILE_TYPE_PIPE 3
#define INVALID_FILE_ATTRIBUTES ((DWORD)-1)
#define INVALID_SET_FILE_POINTER ((DWORD)-1)

#define HEAP_ZERO_MEMORY 0x08
#define HEAP_REALLOC_IN_PLACE_ONLY 0x10

#define DUPLICATE_SAME_ACCESS 2
#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0
#define STILL_ACTIVE 259
#define CREATE_NEW_CONSOLE 0x10
#define DETACHED_PROCESS 0x08
#define STARTF_USESHOWWINDOW 0x01
#define STARTF_USESTDHANDLES 0x100

#define CP_ACP 0
#define CP_OEMCP 1
#define MB_PRECOMPOSED 1

#define EXCEPTION_NONCONTINUABLE 1
#define EXCEPTION_UNWINDING 2
#define EXCEPTION_EXIT_UNWIND 4
#define EXCEPTION_UNWIND (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)
#define EXCEPTION_EXECUTE_HANDLER 1
#define EXCEPTION_CONTINUE_SEARCH 0
#define EXCEPTION_CONTINUE_EXECUTION (-1)
#define ExceptionContinueExecution 0
#define ExceptionContinueSearch 1
#define ExceptionNestedException 2
#define ExceptionCollidedUnwind 3

#define STATUS_ACCESS_VIOLATION 0xC0000005u
#define STATUS_ILLEGAL_INSTRUCTION 0xC000001Du
#define STATUS_PRIVILEGED_INSTRUCTION 0xC0000096u
#define STATUS_FLOAT_DENORMAL_OPERAND 0xC000008Du
#define STATUS_FLOAT_DIVIDE_BY_ZERO 0xC000008Eu
#define STATUS_FLOAT_INEXACT_RESULT 0xC000008Fu
#define STATUS_FLOAT_INVALID_OPERATION 0xC0000090u
#define STATUS_FLOAT_OVERFLOW 0xC0000091u
#define STATUS_FLOAT_STACK_CHECK 0xC0000092u
#define STATUS_FLOAT_UNDERFLOW 0xC0000093u
#define STATUS_INTEGER_DIVIDE_BY_ZERO 0xC0000094u
#define STATUS_INTEGER_OVERFLOW 0xC0000095u

#define CTRL_C_EVENT 0
#define CTRL_BREAK_EVENT 1
#define KEY_EVENT 1
#define ENABLE_PROCESSED_INPUT 1
#define ENABLE_LINE_INPUT 2
#define ENABLE_ECHO_INPUT 4

#define MB_OK 0
#define MB_ABORTRETRYIGNORE 2
#define MB_ICONHAND 0x10
#define MB_TASKMODAL 0x2000
#define MB_SETFOREGROUND 0x10000
#define IDABORT 3
#define IDRETRY 4
#define IDIGNORE 5

#define ERROR_FILE_NOT_FOUND 2
#define ERROR_PATH_NOT_FOUND 3
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define ERROR_INVALID_DATA 13
#define ERROR_NO_MORE_FILES 18
#define ERROR_FILE_EXISTS 80
#define ERROR_INVALID_PARAMETER 87
#define ERROR_BROKEN_PIPE 109
#define ERROR_ALREADY_EXISTS 183
#define ERROR_ENVVAR_NOT_FOUND 203

#define TIME_ZONE_ID_INVALID 0xFFFFFFFFu
#define TIME_ZONE_ID_DAYLIGHT 2

typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;
typedef struct { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME;
typedef struct {
    LONG Bias;
    WCHAR StandardName[32];
    SYSTEMTIME StandardDate;
    LONG StandardBias;
    WCHAR DaylightName[32];
    SYSTEMTIME DaylightDate;
    LONG DaylightBias;
} TIME_ZONE_INFORMATION;

typedef struct {
    DWORD nLength;
    void *lpSecurityDescriptor;
    BOOL bInheritHandle;
} SECURITY_ATTRIBUTES;

typedef struct {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow;
    DWORD dwReserved0, dwReserved1;
    char cFileName[MAX_PATH];
    char cAlternateFileName[14];
} WIN32_FIND_DATAA;

typedef struct {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD nFileSizeHigh, nFileSizeLow;
    DWORD dwReserved0, dwReserved1;
    WCHAR cFileName[MAX_PATH];
    WCHAR cAlternateFileName[14];
} WIN32_FIND_DATAW;

typedef struct {
    DWORD dwFileAttributes;
    FILETIME ftCreationTime, ftLastAccessTime, ftLastWriteTime;
    DWORD dwVolumeSerialNumber;
    DWORD nFileSizeHigh, nFileSizeLow;
    DWORD nNumberOfLinks;
    DWORD nFileIndexHigh, nFileIndexLow;
} BY_HANDLE_FILE_INFORMATION;

typedef struct {
    DWORD cb;
    char *lpReserved, *lpDesktop, *lpTitle;
    DWORD dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags;
    WORD wShowWindow, cbReserved2;
    BYTE *lpReserved2;
    HANDLE hStdInput, hStdOutput, hStdError;
} STARTUPINFOA;

typedef struct {
    HANDLE hProcess, hThread;
    DWORD dwProcessId, dwThreadId;
} PROCESS_INFORMATION;

typedef struct {
    DWORD dwOSVersionInfoSize, dwMajorVersion, dwMinorVersion, dwBuildNumber, dwPlatformId;
    char szCSDVersion[128];
} OSVERSIONINFOA;

typedef struct _EXCEPTION_RECORD {
    DWORD ExceptionCode;
    DWORD ExceptionFlags;
    struct _EXCEPTION_RECORD *ExceptionRecord;
    void *ExceptionAddress;
    DWORD NumberParameters;
    ULONG_PTR ExceptionInformation[15];
} EXCEPTION_RECORD;

typedef struct {
    DWORD ControlWord, StatusWord, TagWord, ErrorOffset, ErrorSelector, DataOffset, DataSelector;
    BYTE RegisterArea[80];
    DWORD Cr0NpxState;
} FLOATING_SAVE_AREA;

typedef struct {
    DWORD ContextFlags;
    DWORD Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
    FLOATING_SAVE_AREA FloatSave;
    DWORD SegGs, SegFs, SegEs, SegDs;
    DWORD Edi, Esi, Ebx, Edx, Ecx, Eax;
    DWORD Ebp, Eip, SegCs, EFlags, Esp, SegSs;
    BYTE ExtendedRegisters[512];
} CONTEXT;

typedef struct {
    EXCEPTION_RECORD *ExceptionRecord;
    CONTEXT *ContextRecord;
} EXCEPTION_POINTERS;

typedef struct {
    void *DebugInfo;
    LONG LockCount, RecursionCount;
    HANDLE OwningThread, LockSemaphore;
    ULONG_PTR SpinCount;
} CRITICAL_SECTION;

typedef struct {
    WORD wVirtualKeyCode;
    WORD wVirtualScanCode;
    union { WCHAR UnicodeChar; char AsciiChar; } uChar;
    DWORD dwControlKeyState;
} KEY_EVENT_RECORD_BODY;

typedef struct {
    WORD EventType;
    WORD pad;
    union {
        struct {
            BOOL bKeyDown;
            WORD wRepeatCount;
            WORD wVirtualKeyCode;
            WORD wVirtualScanCode;
            union { WCHAR UnicodeChar; char AsciiChar; } uChar;
            DWORD dwControlKeyState;
        } KeyEvent;
        BYTE raw[16];
    } Event;
} INPUT_RECORD;

typedef struct {
    void *lpData;
    DWORD cbData;
    BYTE cbOverhead, iRegionIndex;
    WORD wFlags;
    union { struct { HANDLE hMem; DWORD dwReserved[3]; } Block; struct { DWORD a, b; void *c, *d; } Region; };
} PROCESS_HEAP_ENTRY;
#define PROCESS_HEAP_ENTRY_BUSY 0x0004

typedef struct {
    UINT MaxCharSize;
    BYTE DefaultChar[2];
    BYTE LeadByte[12];
} CPINFO;

typedef DWORD(WINAPI *LPTHREAD_START_ROUTINE)(void *);
typedef BOOL(WINAPI *PHANDLER_ROUTINE)(DWORD);
typedef LONG(WINAPI *LPTOP_LEVEL_EXCEPTION_FILTER)(EXCEPTION_POINTERS *);

W32IMP HANDLE WINAPI CreateFileA(const char *, DWORD, DWORD, SECURITY_ATTRIBUTES *, DWORD, DWORD, HANDLE);
W32IMP HANDLE WINAPI CreateFileW(const WCHAR *, DWORD, DWORD, SECURITY_ATTRIBUTES *, DWORD, DWORD, HANDLE);
W32IMP BOOL WINAPI ReadFile(HANDLE, void *, DWORD, DWORD *, void *);
W32IMP BOOL WINAPI WriteFile(HANDLE, const void *, DWORD, DWORD *, void *);
W32IMP BOOL WINAPI CloseHandle(HANDLE);
W32IMP DWORD WINAPI SetFilePointer(HANDLE, LONG, LONG *, DWORD);
W32IMP BOOL WINAPI SetEndOfFile(HANDLE);
W32IMP BOOL WINAPI FlushFileBuffers(HANDLE);
W32IMP DWORD WINAPI GetFileType(HANDLE);
W32IMP DWORD WINAPI GetFileSize(HANDLE, DWORD *);
W32IMP BOOL WINAPI GetFileTime(HANDLE, FILETIME *, FILETIME *, FILETIME *);
W32IMP BOOL WINAPI SetFileTime(HANDLE, const FILETIME *, const FILETIME *, const FILETIME *);
W32IMP BOOL WINAPI GetFileInformationByHandle(HANDLE, BY_HANDLE_FILE_INFORMATION *);
W32IMP BOOL WINAPI LockFile(HANDLE, DWORD, DWORD, DWORD, DWORD);
W32IMP BOOL WINAPI UnlockFile(HANDLE, DWORD, DWORD, DWORD, DWORD);
W32IMP HANDLE WINAPI GetStdHandle(DWORD);
W32IMP BOOL WINAPI SetStdHandle(DWORD, HANDLE);
W32IMP BOOL WINAPI CreatePipe(HANDLE *, HANDLE *, SECURITY_ATTRIBUTES *, DWORD);
W32IMP BOOL WINAPI DuplicateHandle(HANDLE, HANDLE, HANDLE, HANDLE *, DWORD, BOOL, DWORD);
W32IMP BOOL WINAPI PeekNamedPipe(HANDLE, void *, DWORD, DWORD *, DWORD *, DWORD *);
W32IMP BOOL WINAPI DeleteFileA(const char *);
W32IMP BOOL WINAPI DeleteFileW(const WCHAR *);
W32IMP BOOL WINAPI MoveFileA(const char *, const char *);
W32IMP BOOL WINAPI MoveFileW(const WCHAR *, const WCHAR *);
W32IMP DWORD WINAPI GetFileAttributesA(const char *);
W32IMP DWORD WINAPI GetFileAttributesW(const WCHAR *);
W32IMP BOOL WINAPI SetFileAttributesA(const char *, DWORD);
W32IMP BOOL WINAPI SetFileAttributesW(const WCHAR *, DWORD);
W32IMP BOOL WINAPI CreateDirectoryA(const char *, SECURITY_ATTRIBUTES *);
W32IMP BOOL WINAPI CreateDirectoryW(const WCHAR *, SECURITY_ATTRIBUTES *);
W32IMP BOOL WINAPI RemoveDirectoryA(const char *);
W32IMP BOOL WINAPI RemoveDirectoryW(const WCHAR *);
W32IMP BOOL WINAPI SetCurrentDirectoryA(const char *);
W32IMP BOOL WINAPI SetCurrentDirectoryW(const WCHAR *);
W32IMP DWORD WINAPI GetCurrentDirectoryA(DWORD, char *);
W32IMP DWORD WINAPI GetCurrentDirectoryW(DWORD, WCHAR *);
W32IMP DWORD WINAPI GetFullPathNameA(const char *, DWORD, char *, char **);
W32IMP DWORD WINAPI GetFullPathNameW(const WCHAR *, DWORD, WCHAR *, WCHAR **);
W32IMP HANDLE WINAPI FindFirstFileA(const char *, WIN32_FIND_DATAA *);
W32IMP HANDLE WINAPI FindFirstFileW(const WCHAR *, WIN32_FIND_DATAW *);
W32IMP BOOL WINAPI FindNextFileA(HANDLE, WIN32_FIND_DATAA *);
W32IMP BOOL WINAPI FindNextFileW(HANDLE, WIN32_FIND_DATAW *);
W32IMP BOOL WINAPI FindClose(HANDLE);
W32IMP UINT WINAPI GetDriveTypeA(const char *);
W32IMP DWORD WINAPI GetLogicalDrives(void);
W32IMP DWORD WINAPI GetTempPathA(DWORD, char *);
W32IMP BOOL WINAPI GetDiskFreeSpaceA(const char *, DWORD *, DWORD *, DWORD *, DWORD *);

W32IMP HANDLE WINAPI GetProcessHeap(void);
W32IMP HANDLE WINAPI HeapCreate(DWORD, SIZE_T, SIZE_T);
W32IMP void *WINAPI HeapAlloc(HANDLE, DWORD, SIZE_T);
W32IMP void *WINAPI HeapReAlloc(HANDLE, DWORD, void *, SIZE_T);
W32IMP BOOL WINAPI HeapFree(HANDLE, DWORD, void *);
W32IMP SIZE_T WINAPI HeapSize(HANDLE, DWORD, const void *);
W32IMP BOOL WINAPI HeapValidate(HANDLE, DWORD, const void *);
W32IMP BOOL WINAPI HeapWalk(HANDLE, PROCESS_HEAP_ENTRY *);
W32IMP SIZE_T WINAPI HeapCompact(HANDLE, DWORD);
W32IMP void *WINAPI VirtualAlloc(void *, SIZE_T, DWORD, DWORD);

W32IMP char *WINAPI GetCommandLineA(void);
W32IMP WCHAR *WINAPI GetCommandLineW(void);
W32IMP char *WINAPI GetEnvironmentStrings(void);
W32IMP WCHAR *WINAPI GetEnvironmentStringsW(void);
W32IMP BOOL WINAPI FreeEnvironmentStringsA(char *);
W32IMP BOOL WINAPI FreeEnvironmentStringsW(WCHAR *);
W32IMP DWORD WINAPI GetEnvironmentVariableA(const char *, char *, DWORD);
W32IMP BOOL WINAPI SetEnvironmentVariableA(const char *, const char *);
W32IMP BOOL WINAPI SetEnvironmentVariableW(const WCHAR *, const WCHAR *);
W32IMP DWORD WINAPI GetModuleFileNameA(HMODULE, char *, DWORD);
W32IMP DWORD WINAPI GetModuleFileNameW(HMODULE, WCHAR *, DWORD);
W32IMP HMODULE WINAPI GetModuleHandleA(const char *);
W32IMP HMODULE WINAPI LoadLibraryA(const char *);
W32IMP FARPROC WINAPI GetProcAddress(HMODULE, const char *);
W32IMP DWORD WINAPI GetVersion(void);
W32IMP BOOL WINAPI GetVersionExA(OSVERSIONINFOA *);
W32IMP void WINAPI GetStartupInfoA(STARTUPINFOA *);
W32IMP void WINAPI ExitProcess(UINT) __attribute__((noreturn));
W32IMP BOOL WINAPI TerminateProcess(HANDLE, UINT);
W32IMP HANDLE WINAPI GetCurrentProcess(void);
W32IMP DWORD WINAPI GetCurrentProcessId(void);
W32IMP DWORD WINAPI GetCurrentThreadId(void);
W32IMP HANDLE WINAPI GetCurrentThread(void);
W32IMP HANDLE WINAPI CreateThread(SECURITY_ATTRIBUTES *, SIZE_T, LPTHREAD_START_ROUTINE, void *, DWORD, DWORD *);
W32IMP void WINAPI ExitThread(DWORD) __attribute__((noreturn));
W32IMP BOOL WINAPI CreateProcessA(const char *, char *, SECURITY_ATTRIBUTES *, SECURITY_ATTRIBUTES *, BOOL, DWORD,
                                  void *, const char *, STARTUPINFOA *, PROCESS_INFORMATION *);
W32IMP DWORD WINAPI WaitForSingleObject(HANDLE, DWORD);
W32IMP BOOL WINAPI GetExitCodeProcess(HANDLE, DWORD *);
W32IMP DWORD WINAPI GetLastError(void);
W32IMP void WINAPI SetLastError(DWORD);
W32IMP void WINAPI OutputDebugStringA(const char *);
W32IMP void WINAPI Sleep(DWORD);
W32IMP DWORD WINAPI GetTickCount(void);
W32IMP UINT WINAPI SetErrorMode(UINT);
W32IMP DWORD WINAPI SearchPathA(const char *, const char *, const char *, DWORD, char *, char **);

W32IMP void WINAPI RaiseException(DWORD, DWORD, DWORD, const ULONG_PTR *);
W32IMP LONG WINAPI UnhandledExceptionFilter(EXCEPTION_POINTERS *);
W32IMP void WINAPI RtlUnwind(void *, void *, EXCEPTION_RECORD *, void *);
W32IMP BOOL WINAPI SetConsoleCtrlHandler(PHANDLER_ROUTINE, BOOL);
W32IMP void WINAPI DebugBreak(void);

W32IMP void WINAPI InitializeCriticalSection(CRITICAL_SECTION *);
W32IMP void WINAPI EnterCriticalSection(CRITICAL_SECTION *);
W32IMP void WINAPI LeaveCriticalSection(CRITICAL_SECTION *);
W32IMP void WINAPI DeleteCriticalSection(CRITICAL_SECTION *);

W32IMP void WINAPI GetSystemTimeAsFileTime(FILETIME *);
W32IMP void WINAPI GetLocalTime(SYSTEMTIME *);
W32IMP void WINAPI GetSystemTime(SYSTEMTIME *);
W32IMP BOOL WINAPI FileTimeToSystemTime(const FILETIME *, SYSTEMTIME *);
W32IMP BOOL WINAPI SystemTimeToFileTime(const SYSTEMTIME *, FILETIME *);
W32IMP BOOL WINAPI FileTimeToLocalFileTime(const FILETIME *, FILETIME *);
W32IMP BOOL WINAPI LocalFileTimeToFileTime(const FILETIME *, FILETIME *);
W32IMP DWORD WINAPI GetTimeZoneInformation(TIME_ZONE_INFORMATION *);

W32IMP int WINAPI MultiByteToWideChar(UINT, DWORD, const char *, int, WCHAR *, int);
W32IMP int WINAPI WideCharToMultiByte(UINT, DWORD, const WCHAR *, int, char *, int, const char *, BOOL *);
W32IMP UINT WINAPI GetACP(void);
W32IMP UINT WINAPI GetOEMCP(void);
W32IMP BOOL WINAPI GetCPInfo(UINT, CPINFO *);
W32IMP int WINAPI LCMapStringA(DWORD, DWORD, const char *, int, char *, int);
W32IMP int WINAPI CompareStringA(DWORD, DWORD, const char *, int, const char *, int);
W32IMP BOOL WINAPI GetStringTypeA(DWORD, DWORD, const char *, int, WORD *);
W32IMP BOOL WINAPI GetStringTypeW(DWORD, const WCHAR *, int, WORD *);

W32IMP BOOL WINAPI ReadConsoleInputA(HANDLE, INPUT_RECORD *, DWORD, DWORD *);
W32IMP BOOL WINAPI PeekConsoleInputA(HANDLE, INPUT_RECORD *, DWORD, DWORD *);
W32IMP BOOL WINAPI GetNumberOfConsoleInputEvents(HANDLE, DWORD *);
W32IMP BOOL WINAPI GetConsoleMode(HANDLE, DWORD *);
W32IMP BOOL WINAPI SetConsoleMode(HANDLE, DWORD);
W32IMP BOOL WINAPI WriteConsoleA(HANDLE, const void *, DWORD, DWORD *, void *);
W32IMP BOOL WINAPI ReadConsoleA(HANDLE, void *, DWORD, DWORD *, void *);
W32IMP BOOL WINAPI FlushConsoleInputBuffer(HANDLE);

#endif
