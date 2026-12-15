/* Reading resources straight out of a PE file on disk, without loading it:
 * used by SHELL32 (ExtractIcon, SHGetFileInfo) and VERSION.DLL
 * (GetFileVersionInfo). Loading with LOAD_LIBRARY_AS_DATAFILE would map the
 * image (and bind its imports) for the rest of the process's life and fails
 * for executables without relocations; this reads only the headers and the
 * section that holds the resource directory.
 *
 * Header-only: every function is static. */
#ifndef INF_PERES_H
#define INF_PERES_H
#include <windows.h>

typedef struct {
    BYTE *sec;       /* the section containing the resource directory */
    DWORD sec_rva;   /* its virtual address */
    DWORD sec_size;  /* bytes read */
    DWORD res_rva;   /* resource directory RVA */
    WORD machine, characteristics, subsystem;
    DWORD major_os;
} PEFILE;

static void pe_close(PEFILE *pe)
{
    if (pe->sec)
        HeapFree(GetProcessHeap(), 0, pe->sec);
    pe->sec = NULL;
}

static BOOL pe_read_at(HANDLE h, DWORD off, void *buf, DWORD n)
{
    DWORD got = 0;
    if (SetFilePointer(h, off, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR)
        return FALSE;
    return ReadFile(h, buf, n, &got, NULL) && got == n;
}

/* FALSE when the file is missing or not a PE image; with no resources the
 * call succeeds and pe->sec stays NULL */
static BOOL pe_open(LPCSTR path, PEFILE *pe)
{
    memset(pe, 0, sizeof *pe);
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    BOOL ok = FALSE;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS32 nt;
    if (!pe_read_at(h, 0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE)
        goto out;
    if (!pe_read_at(h, dos.e_lfanew, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE)
        goto out;
    pe->machine = nt.FileHeader.Machine;
    pe->characteristics = nt.FileHeader.Characteristics;
    pe->subsystem = nt.OptionalHeader.Subsystem;
    pe->major_os = nt.OptionalHeader.MajorSubsystemVersion;
    ok = TRUE;
    if (nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_RESOURCE)
        goto out;
    DWORD rrva = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE].VirtualAddress;
    if (!rrva)
        goto out;
    DWORD soff = dos.e_lfanew + 4 + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    for (int i = 0; i < nt.FileHeader.NumberOfSections && i < 96; i++) {
        IMAGE_SECTION_HEADER s;
        if (!pe_read_at(h, soff + i * sizeof s, &s, sizeof s))
            break;
        DWORD vsize = s.Misc.VirtualSize ? s.Misc.VirtualSize : s.SizeOfRawData;
        if (rrva >= s.VirtualAddress && rrva < s.VirtualAddress + vsize) {
            DWORD n = s.SizeOfRawData < vsize ? s.SizeOfRawData : vsize;
            if (n > 32 * 1024 * 1024)
                break;
            pe->sec = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, vsize + 16);
            if (!pe->sec)
                break;
            if (n && !pe_read_at(h, s.PointerToRawData, pe->sec, n)) {
                pe_close(pe);
                break;
            }
            pe->sec_rva = s.VirtualAddress;
            pe->sec_size = vsize;
            pe->res_rva = rrva;
            break;
        }
    }
out:
    CloseHandle(h);
    return ok;
}

static void *pe_rva(PEFILE *pe, DWORD rva, DWORD n)
{
    if (!pe->sec || rva < pe->sec_rva || rva - pe->sec_rva + n > pe->sec_size)
        return NULL;
    return pe->sec + (rva - pe->sec_rva);
}

static IMAGE_RESOURCE_DIRECTORY *pe_dir(PEFILE *pe, DWORD off)
{
    IMAGE_RESOURCE_DIRECTORY *d = pe_rva(pe, pe->res_rva + off, sizeof *d);
    if (!d)
        return NULL;
    if (!pe_rva(pe, pe->res_rva + off, sizeof *d + (d->NumberOfNamedEntries + d->NumberOfIdEntries) * 8))
        return NULL;
    return d;
}

/* compare a directory entry with an id (<0x10000) or a name ("#12" works too) */
static BOOL pe_entry_is(PEFILE *pe, IMAGE_RESOURCE_DIRECTORY_ENTRY *e, LPCSTR name)
{
    if ((ULONG_PTR)name < 0x10000)
        return !e->NameIsString && e->Id == (WORD)(ULONG_PTR)name;
    if (name[0] == '#') {
        DWORD id = 0;
        for (const char *p = name + 1; *p >= '0' && *p <= '9'; p++)
            id = id * 10 + (*p - '0');
        return !e->NameIsString && e->Id == id;
    }
    if (!e->NameIsString)
        return FALSE;
    IMAGE_RESOURCE_DIR_STRING_U *s = pe_rva(pe, pe->res_rva + e->NameOffset, 2);
    if (!s || !pe_rva(pe, pe->res_rva + e->NameOffset, 2 + s->Length * 2))
        return FALSE;
    int l = lstrlenA(name);
    if (s->Length != l)
        return FALSE;
    for (int i = 0; i < l; i++) {
        WCHAR a = s->NameString[i];
        char b = name[i];
        if (a >= 'a' && a <= 'z')
            a -= 32;
        if (b >= 'a' && b <= 'z')
            b -= 32;
        if (a != (WCHAR)(BYTE)b)
            return FALSE;
    }
    return TRUE;
}

static IMAGE_RESOURCE_DIRECTORY_ENTRY *pe_lookup(PEFILE *pe, IMAGE_RESOURCE_DIRECTORY *d, LPCSTR name)
{
    IMAGE_RESOURCE_DIRECTORY_ENTRY *e = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(d + 1);
    int n = d->NumberOfNamedEntries + d->NumberOfIdEntries;
    for (int i = 0; i < n; i++)
        if (pe_entry_is(pe, &e[i], name))
            return &e[i];
    return NULL;
}

/* data of the leaf below a name entry; language 0 = prefer neutral/US English */
static void *pe_leaf(PEFILE *pe, IMAGE_RESOURCE_DIRECTORY_ENTRY *ne, WORD lang, DWORD *size)
{
    if (!ne->DataIsDirectory)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY *ld = pe_dir(pe, ne->OffsetToDirectory);
    if (!ld)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *le = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(ld + 1);
    int n = ld->NumberOfNamedEntries + ld->NumberOfIdEntries, pick = -1;
    for (int i = 0; i < n; i++) {
        if (le[i].DataIsDirectory)
            continue;
        if (pick < 0)
            pick = i;
        if (lang ? le[i].Id == lang : (le[i].Id == 0 || le[i].Id == 0x409)) {
            pick = i;
            break;
        }
    }
    if (pick < 0)
        return NULL;
    IMAGE_RESOURCE_DATA_ENTRY *de = pe_rva(pe, pe->res_rva + le[pick].OffsetToData, sizeof *de);
    if (!de)
        return NULL;
    void *p = pe_rva(pe, de->OffsetToData, de->Size);
    if (p && size)
        *size = de->Size;
    return p;
}

static void *pe_find(PEFILE *pe, LPCSTR type, LPCSTR name, WORD lang, DWORD *size)
{
    IMAGE_RESOURCE_DIRECTORY *root = pe->sec ? pe_dir(pe, 0) : NULL;
    if (!root)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *te = pe_lookup(pe, root, type);
    if (!te || !te->DataIsDirectory)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY *nd = pe_dir(pe, te->OffsetToDirectory);
    if (!nd)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *ne = pe_lookup(pe, nd, name);
    return ne ? pe_leaf(pe, ne, lang, size) : NULL;
}

/* the index-th resource of a type, in directory order (names first, then ids);
 * index < 0 means the count */
static int pe_count(PEFILE *pe, LPCSTR type)
{
    IMAGE_RESOURCE_DIRECTORY *root = pe->sec ? pe_dir(pe, 0) : NULL;
    if (!root)
        return 0;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *te = pe_lookup(pe, root, type);
    if (!te || !te->DataIsDirectory)
        return 0;
    IMAGE_RESOURCE_DIRECTORY *nd = pe_dir(pe, te->OffsetToDirectory);
    return nd ? nd->NumberOfNamedEntries + nd->NumberOfIdEntries : 0;
}

static void *pe_nth(PEFILE *pe, LPCSTR type, int index, DWORD *size, WORD *id_out)
{
    IMAGE_RESOURCE_DIRECTORY *root = pe->sec ? pe_dir(pe, 0) : NULL;
    if (!root)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *te = pe_lookup(pe, root, type);
    if (!te || !te->DataIsDirectory)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY *nd = pe_dir(pe, te->OffsetToDirectory);
    if (!nd || index < 0 || index >= nd->NumberOfNamedEntries + nd->NumberOfIdEntries)
        return NULL;
    IMAGE_RESOURCE_DIRECTORY_ENTRY *e = (IMAGE_RESOURCE_DIRECTORY_ENTRY *)(nd + 1) + index;
    if (id_out)
        *id_out = e->NameIsString ? 0 : e->Id;
    return pe_leaf(pe, e, 0, size);
}
#endif
