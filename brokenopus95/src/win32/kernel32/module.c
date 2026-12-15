/* Modules: LoadLibrary, GetProcAddress, module names, and resources. */
#include "k32.h"

IMAGE_NT_HEADERS *k32_nt(HMODULE m)
{
    if (!m)
        return NULL;
    IMAGE_DOS_HEADER *d = (IMAGE_DOS_HEADER *)m;
    if (d->e_magic != IMAGE_DOS_SIGNATURE)
        return NULL;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((u8 *)m + d->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return NULL;
    return nt;
}

HMODULE WINAPI GetModuleHandleA(LPCSTR name)
{
    u32 r = SYSCALL(SYS_GET_MODULE, (u32)name);
    if (SYSERR(r) || !r) {
        set_last_error(ERROR_MOD_NOT_FOUND);
        return NULL;
    }
    return (HMODULE)r;
}

HMODULE WINAPI GetModuleHandleW(LPCWSTR name)
{
    if (!name)
        return GetModuleHandleA(NULL);
    char a[MAX_PATH];
    k32_w2a(name, a, sizeof a);
    return GetModuleHandleA(a);
}

DWORD WINAPI GetModuleFileNameA(HMODULE m, LPSTR buf, DWORD n)
{
    if (!buf || !n)
        return 0;
    u32 r = SYSCALL(SYS_MODULE_NAME, (u32)m, (u32)buf, n);
    if (K32_ERR(r)) {
        buf[0] = 0;
        return 0;
    }
    return r;
}

DWORD WINAPI GetModuleFileNameW(HMODULE m, LPWSTR buf, DWORD n)
{
    char a[MAX_PATH];
    DWORD r = GetModuleFileNameA(m, a, sizeof a);
    if (!r)
        return 0;
    k32_a2w(a, buf, n);
    return k_wcslen(buf);
}

static FARPROC export_find(HMODULE m, LPCSTR name, int depth)
{
    IMAGE_NT_HEADERS *nt = k32_nt(m);
    if (!nt || depth > 8)
        return NULL;
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
    if (!dd->VirtualAddress)
        return NULL;
    u8 *base = (u8 *)m;
    IMAGE_EXPORT_DIRECTORY *ed = (IMAGE_EXPORT_DIRECTORY *)(base + dd->VirtualAddress);
    DWORD *funcs = (DWORD *)(base + ed->AddressOfFunctions);
    DWORD *names = (DWORD *)(base + ed->AddressOfNames);
    WORD *ords = (WORD *)(base + ed->AddressOfNameOrdinals);
    DWORD idx = (DWORD)-1;
    if ((u32)name < 0x10000) {
        idx = (u32)name - ed->Base;
    } else {
        int lo = 0, hi = (int)ed->NumberOfNames - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            const char *s = (const char *)(base + names[mid]);
            const char *a = name, *b = s;
            while (*a && *a == *b)
                a++, b++;
            int c = (u8)*a - (u8)*b;
            if (!c) {
                idx = ords[mid];
                break;
            }
            if (c < 0)
                hi = mid - 1;
            else
                lo = mid + 1;
        }
        if (idx == (DWORD)-1) {
            for (DWORD i = 0; i < ed->NumberOfNames; i++) {
                const char *s = (const char *)(base + names[i]);
                const char *a = name, *b = s;
                while (*a && *a == *b)
                    a++, b++;
                if (*a == *b) {
                    idx = ords[i];
                    break;
                }
            }
        }
    }
    if (idx >= ed->NumberOfFunctions || !funcs[idx])
        return NULL;
    DWORD rva = funcs[idx];
    if (rva >= dd->VirtualAddress && rva < dd->VirtualAddress + dd->Size) {
        /* forwarder "DLL.Function" */
        const char *fw = (const char *)(base + rva);
        char dll[MAX_PATH];
        int i = 0;
        while (fw[i] && fw[i] != '.' && i < MAX_PATH - 5) {
            dll[i] = fw[i];
            i++;
        }
        dll[i] = 0;
        if (fw[i] != '.')
            return NULL;
        HMODULE t = LoadLibraryA(dll);
        if (!t)
            return NULL;
        const char *fn = fw + i + 1;
        if (*fn == '#') {
            u32 o = 0;
            for (fn++; *fn >= '0' && *fn <= '9'; fn++)
                o = o * 10 + (*fn - '0');
            return export_find(t, (LPCSTR)o, depth + 1);
        }
        return export_find(t, fn, depth + 1);
    }
    return (FARPROC)(base + rva);
}

FARPROC WINAPI GetProcAddress(HMODULE m, LPCSTR name)
{
    if (!m)
        m = GetModuleHandleA(NULL);
    FARPROC f = export_find(m, name, 0);
    if (!f) {
        if ((u32)name >= 0x10000)
            inf_log("GetProcAddress: %s not found", name);
        set_last_error(ERROR_PROC_NOT_FOUND);
    }
    return f;
}

/* LOAD_LIBRARY_AS_DATAFILE: the file laid out like an image (headers and
 * sections at their RVAs) so the resource functions work on it, without
 * resolving imports, relocating or running any of its code. Loading an EXE
 * for its icons must not fail because the EXE imports a DLL that is absent. */
#define MAX_DATAFILES 32
struct datafile {
    void *base;
    int refs;
    char path[MAX_PATH];
};

/* KERNEL32's data is shared by every process, and these are addresses in
 * this process: keep the table in the process's own heap */
static struct datafile *datafile_table(void)
{
    u32 *pd = pdata();
    if (!pd[PD_PRIVATE])
        pd[PD_PRIVATE] = (u32)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, MAX_DATAFILES * sizeof(struct datafile));
    return (struct datafile *)pd[PD_PRIVATE];
}

static HMODULE load_datafile(LPCSTR name)
{
    char path[MAX_PATH];
    HANDLE f = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        char *fp;
        if (!SearchPathA(NULL, name, ".dll", sizeof path, path, &fp))
            return NULL;
        f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (f == INVALID_HANDLE_VALUE)
            return NULL;
    } else
        k_strncpy0(path, name, sizeof path);
    struct datafile *datafiles = datafile_table();
    for (int i = 0; datafiles && i < MAX_DATAFILES; i++)
        if (datafiles[i].base && !k_stricmp(datafiles[i].path, path)) {
            CloseHandle(f);
            datafiles[i].refs++;
            return (HMODULE)datafiles[i].base;
        }
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    DWORD got = 0;
    void *base = NULL;
    if (!ReadFile(f, &dos, sizeof dos, &got, NULL) || got != sizeof dos || dos.e_magic != IMAGE_DOS_SIGNATURE)
        goto bad;
    SetFilePointer(f, dos.e_lfanew, NULL, FILE_BEGIN);
    if (!ReadFile(f, &nt, sizeof nt, &got, NULL) || got != sizeof nt || nt.Signature != IMAGE_NT_SIGNATURE)
        goto bad;
    DWORD size = nt.OptionalHeader.SizeOfImage, hsize = nt.OptionalHeader.SizeOfHeaders;
    if (!size || size > 64 * 1024 * 1024 || hsize > size)
        goto bad;
    base = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!base)
        goto bad;
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    ReadFile(f, base, hsize, &got, NULL);
    IMAGE_NT_HEADERS *mnt = (IMAGE_NT_HEADERS *)((u8 *)base + dos.e_lfanew);
    IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(mnt);
    for (int i = 0; i < mnt->FileHeader.NumberOfSections; i++) {
        DWORD n = sec[i].SizeOfRawData;
        if (sec[i].VirtualAddress >= size)
            continue;
        if (sec[i].VirtualAddress + n > size)
            n = size - sec[i].VirtualAddress;
        if (!n || !sec[i].PointerToRawData)
            continue;
        SetFilePointer(f, sec[i].PointerToRawData, NULL, FILE_BEGIN);
        ReadFile(f, (u8 *)base + sec[i].VirtualAddress, n, &got, NULL);
    }
    CloseHandle(f);
    for (int i = 0; datafiles && i < MAX_DATAFILES; i++)
        if (!datafiles[i].base) {
            datafiles[i].base = base;
            datafiles[i].refs = 1;
            k_strncpy0(datafiles[i].path, path, MAX_PATH);
            break;
        }
    return (HMODULE)base;
bad:
    CloseHandle(f);
    if (base)
        VirtualFree(base, 0, MEM_RELEASE);
    set_last_error(ERROR_BAD_EXE_FORMAT);
    return NULL;
}

HMODULE WINAPI LoadLibraryExA(LPCSTR name, HANDLE file, DWORD flags)
{
    if (!name || !*name) {
        set_last_error(ERROR_INVALID_PARAMETER);
        return NULL;
    }
    if (flags & LOAD_LIBRARY_AS_DATAFILE) {
        /* a module already loaded serves as its own data file */
        HMODULE have = GetModuleHandleA(name);
        if (have)
            return have;
        return load_datafile(name);
    }
    struct inf_init_entry mods[16];
    int nnew = 0;
    u32 base = SYSCALL(SYS_LOAD_LIBRARY, (u32)name, (u32)mods, 16, (u32)&nnew);
    if (SYSERR(base) || !base) {
        set_last_error(SYSERR(base) ? (u32) - (int)base : ERROR_MOD_NOT_FOUND);
        inf_log("LoadLibrary(%s) failed", name);
        return NULL;
    }
    if (flags & (LOAD_LIBRARY_AS_DATAFILE | DONT_RESOLVE_DLL_REFERENCES))
        return (HMODULE)base;
    struct inf_peb *peb = inf_peb();
    for (int i = 0; i < nnew; i++) {
        if (peb->ninit < 32)
            peb->init[peb->ninit++] = mods[i];
        if (mods[i].entry) {
            BOOL ok = ((BOOL(WINAPI *)(HINSTANCE, DWORD, LPVOID))mods[i].entry)((HINSTANCE)mods[i].base,
                                                                              DLL_PROCESS_ATTACH, NULL);
            if (!ok && mods[i].base == base) {
                set_last_error(ERROR_DLL_INIT_FAILED);
                return NULL;
            }
        }
    }
    return (HMODULE)base;
}

HMODULE WINAPI LoadLibraryA(LPCSTR name) { return LoadLibraryExA(name, NULL, 0); }

HMODULE WINAPI LoadLibraryW(LPCWSTR name)
{
    char a[MAX_PATH];
    if (!name)
        return NULL;
    k32_w2a(name, a, sizeof a);
    return LoadLibraryA(a);
}

HMODULE WINAPI LoadLibraryExW(LPCWSTR name, HANDLE f, DWORD flags)
{
    char a[MAX_PATH];
    if (!name)
        return NULL;
    k32_w2a(name, a, sizeof a);
    return LoadLibraryExA(a, f, flags);
}

BOOL WINAPI FreeLibrary(HMODULE m)
{
    struct datafile *datafiles = (struct datafile *)pdata()[PD_PRIVATE];
    for (int i = 0; datafiles && i < MAX_DATAFILES; i++)
        if (datafiles[i].base && datafiles[i].base == (void *)m) {
            if (--datafiles[i].refs <= 0) {
                VirtualFree(datafiles[i].base, 0, MEM_RELEASE);
                datafiles[i].base = NULL;
            }
            return TRUE;
        }
    /* code modules stay mapped until the process ends */
    return m != NULL;
}
void WINAPI FreeLibraryAndExitThread(HMODULE m, DWORD code) { ExitThread(code); }

DWORD WINAPI LoadModule(LPCSTR name, LPVOID params)
{
    UINT r = WinExec(name, SW_SHOWNORMAL);
    return r;
}

/* ------------------------------------------------------------------ resources */
static bool res_name_eq(u8 *base, IMAGE_RESOURCE_DIRECTORY_ENTRY *e, LPCSTR name)
{
    if ((u32)name < 0x10000)
        return !e->NameIsString && e->Id == (u16)(u32)name;
    if (name[0] == '#') {
        u32 id = 0;
        for (const char *p = name + 1; *p >= '0' && *p <= '9'; p++)
            id = id * 10 + (*p - '0');
        return !e->NameIsString && e->Id == id;
    }
    if (!e->NameIsString)
        return false;
    IMAGE_RESOURCE_DIR_STRING_U *s = (IMAGE_RESOURCE_DIR_STRING_U *)(base + e->NameOffset);
    int l = k_strlen(name);
    if (s->Length != l)
        return false;
    for (int i = 0; i < l; i++) {
        WCHAR c = s->NameString[i];
        if (c > 127 || k_toupper(c) != k_toupper((u8)name[i]))
            return false;
    }
    return true;
}

static IMAGE_RESOURCE_DIRECTORY *res_root(HMODULE m, u8 **rbase)
{
    IMAGE_NT_HEADERS *nt = k32_nt(m);
    if (!nt)
        return NULL;
    IMAGE_DATA_DIRECTORY *dd = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE];
    if (!dd->VirtualAddress)
        return NULL;
    *rbase = (u8 *)m + dd->VirtualAddress;
    return (IMAGE_RESOURCE_DIRECTORY *)*rbase;
}

static IMAGE_RESOURCE_DIRECTORY_ENTRY *res_find(u8 *rbase, IMAGE_RESOURCE_DIRECTORY *dir, LPCSTR name)
{
    IMAGE_RESOURCE_DIRECTORY_ENTRY *e = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    int n = dir->NumberOfNamedEntries + dir->NumberOfIdEntries;
    for (int i = 0; i < n; i++)
        if (res_name_eq(rbase, &e[i], name))
            return &e[i];
    return NULL;
}

HRSRC WINAPI FindResourceExA(HMODULE m, LPCSTR type, LPCSTR name, WORD lang)
{
    if (!m)
        m = GetModuleHandleA(NULL);
    u8 *rb;
    IMAGE_RESOURCE_DIRECTORY *root = res_root(m, &rb);
    if (!root)
        goto fail;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *te = res_find(rb, root, type);
    if (!te || !te->DataIsDirectory)
        goto fail;
    IMAGE_RESOURCE_DIRECTORY *nd = (IMAGE_RESOURCE_DIRECTORY *)(rb + te->OffsetToDirectory);
    IMAGE_RESOURCE_DIRECTORY_ENTRY *ne = res_find(rb, nd, name);
    if (!ne || !ne->DataIsDirectory)
        goto fail;
    IMAGE_RESOURCE_DIRECTORY *ld = (IMAGE_RESOURCE_DIRECTORY *)(rb + ne->OffsetToDirectory);
    IMAGE_RESOURCE_DIRECTORY_ENTRY *le = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(ld + 1);
    int n = ld->NumberOfNamedEntries + ld->NumberOfIdEntries;
    if (!n)
        goto fail;
    int pick = 0;
    for (int i = 0; i < n; i++)
        if (!le[i].NameIsString && (le[i].Id == lang || (lang == 0 && (le[i].Id == 0x409 || le[i].Id == 0))))
            pick = i;
    if (le[pick].DataIsDirectory)
        goto fail;
    return (HRSRC)(rb + le[pick].OffsetToData);
fail:
    set_last_error(ERROR_RESOURCE_NAME_NOT_FOUND);
    return NULL;
}

HRSRC WINAPI FindResourceA(HMODULE m, LPCSTR name, LPCSTR type) { return FindResourceExA(m, type, name, 0); }

static LPCSTR w2a_res(LPCWSTR w, char *buf, int n)
{
    if ((u32)w < 0x10000)
        return (LPCSTR)w;
    k32_w2a(w, buf, n);
    return buf;
}

HRSRC WINAPI FindResourceW(HMODULE m, LPCWSTR name, LPCWSTR type)
{
    char a[128], b[128];
    return FindResourceExA(m, w2a_res(type, b, sizeof b), w2a_res(name, a, sizeof a), 0);
}

HRSRC WINAPI FindResourceExW(HMODULE m, LPCWSTR type, LPCWSTR name, WORD lang)
{
    char a[128], b[128];
    return FindResourceExA(m, w2a_res(type, b, sizeof b), w2a_res(name, a, sizeof a), lang);
}

HGLOBAL WINAPI LoadResource(HMODULE m, HRSRC r)
{
    if (!r)
        return NULL;
    if (!m)
        m = GetModuleHandleA(NULL);
    IMAGE_RESOURCE_DATA_ENTRY *de = (IMAGE_RESOURCE_DATA_ENTRY *)r;
    return (HGLOBAL)((u8 *)m + de->OffsetToData);
}

LPVOID WINAPI LockResource(HGLOBAL h) { return (LPVOID)h; }
BOOL WINAPI FreeResource(HGLOBAL h) { return FALSE; }
DWORD WINAPI SizeofResource(HMODULE m, HRSRC r) { return r ? ((IMAGE_RESOURCE_DATA_ENTRY *)r)->Size : 0; }

BOOL WINAPI EnumResourceNamesA(HMODULE m, LPCSTR type, ENUMRESNAMEPROCA f, LONG_PTR p)
{
    if (!m)
        m = GetModuleHandleA(NULL);
    u8 *rb;
    IMAGE_RESOURCE_DIRECTORY *root = res_root(m, &rb);
    if (!root)
        return FALSE;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *te = res_find(rb, root, type);
    if (!te || !te->DataIsDirectory)
        return FALSE;
    IMAGE_RESOURCE_DIRECTORY *nd = (IMAGE_RESOURCE_DIRECTORY *)(rb + te->OffsetToDirectory);
    IMAGE_RESOURCE_DIRECTORY_ENTRY *e = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(nd + 1);
    int n = nd->NumberOfNamedEntries + nd->NumberOfIdEntries;
    for (int i = 0; i < n; i++) {
        char buf[128];
        LPSTR nm;
        if (e[i].NameIsString) {
            IMAGE_RESOURCE_DIR_STRING_U *s = (IMAGE_RESOURCE_DIR_STRING_U *)(rb + e[i].NameOffset);
            int k = 0;
            for (; k < s->Length && k < 127; k++)
                buf[k] = (char)s->NameString[k];
            buf[k] = 0;
            nm = buf;
        } else {
            nm = (LPSTR)(u32)e[i].Id;
        }
        if (!f(m, type, nm, p))
            break;
    }
    return TRUE;
}

BOOL WINAPI EnumResourceTypesA(HMODULE m, ENUMRESTYPEPROCA f, LONG_PTR p)
{
    if (!m)
        m = GetModuleHandleA(NULL);
    u8 *rb;
    IMAGE_RESOURCE_DIRECTORY *root = res_root(m, &rb);
    if (!root)
        return FALSE;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *e = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(root + 1);
    int n = root->NumberOfNamedEntries + root->NumberOfIdEntries;
    for (int i = 0; i < n; i++)
        if (!e[i].NameIsString && !f(m, (LPSTR)(u32)e[i].Id, p))
            break;
    return TRUE;
}

BOOL WINAPI EnumResourceLanguagesA(HMODULE m, LPCSTR type, LPCSTR name, ENUMRESLANGPROCA f, LONG_PTR p)
{
    if (FindResourceExA(m, type, name, 0))
        f(m, type, name, 0x409, p);
    return TRUE;
}
