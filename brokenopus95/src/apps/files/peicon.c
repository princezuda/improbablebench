/* Infinity Files: icons of programs, read from the RT_GROUP_ICON / RT_ICON
 * resources of a PE file with plain file reads (the file is never mapped or
 * loaded as a module), and a small cache keyed by path and size. */
#include "../../win32/infimg/appkit/kit.h"
#include "files.h"

static BOOL rd(HANDLE f, DWORD off, void *buf, DWORD n)
{
    DWORD got = 0;
    if (SetFilePointer(f, (LONG)off, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER && GetLastError())
        return FALSE;
    return ReadFile(f, buf, n, &got, NULL) && got == n;
}

/* find the first entry of `type` (and `id` when nonzero) in the resource tree:
 * returns the data entry's offset within rs, or -1 */
static int find_res(const BYTE *rs, DWORD rlen, WORD type, WORD id)
{
    if (rlen < 16)
        return -1;
    const IMAGE_RESOURCE_DIRECTORY *root = (const void *)rs;
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *e = (const void *)(root + 1);
    int n = root->NumberOfNamedEntries + root->NumberOfIdEntries;
    for (int i = 0; i < n; i++) {
        if ((BYTE *)(e + i + 1) > rs + rlen)
            return -1;
        if ((e[i].Name & 0x80000000u) || (WORD)e[i].Name != type || !(e[i].OffsetToData & 0x80000000u))
            continue;
        DWORD o = e[i].OffsetToData & 0x7fffffff;
        if (o + 16 > rlen)
            return -1;
        const IMAGE_RESOURCE_DIRECTORY *d2 = (const void *)(rs + o);
        const IMAGE_RESOURCE_DIRECTORY_ENTRY *e2 = (const void *)(d2 + 1);
        int n2 = d2->NumberOfNamedEntries + d2->NumberOfIdEntries;
        for (int k = 0; k < n2; k++) {
            if ((BYTE *)(e2 + k + 1) > rs + rlen)
                return -1;
            if (id && ((e2[k].Name & 0x80000000u) || (WORD)e2[k].Name != id))
                continue;
            DWORD o2 = e2[k].OffsetToData;
            if (o2 & 0x80000000u) {
                o2 &= 0x7fffffff;
                if (o2 + 16 + 8 > rlen)
                    return -1;
                const IMAGE_RESOURCE_DIRECTORY *d3 = (const void *)(rs + o2);
                const IMAGE_RESOURCE_DIRECTORY_ENTRY *e3 = (const void *)(d3 + 1);
                if (d3->NumberOfNamedEntries + d3->NumberOfIdEntries < 1)
                    continue;
                o2 = e3[0].OffsetToData;
                if (o2 & 0x80000000u)
                    continue;
            }
            if (o2 + sizeof(IMAGE_RESOURCE_DATA_ENTRY) > rlen)
                return -1;
            return (int)o2;
        }
    }
    return -1;
}

static HICON load_pe_icon(const char *path, int size)
{
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    HICON icon = NULL;
    BYTE *rs = NULL;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS32 nt;
    if (!rd(f, 0, &dos, sizeof dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        dos.e_lfanew > 0x10000 || !rd(f, dos.e_lfanew, &nt, sizeof nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_RESOURCE)
        goto out;
    DWORD rva = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE].VirtualAddress;
    DWORD rlen = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE].Size;
    if (!rva || !rlen || rlen > 4u * 1024 * 1024)
        goto out;
    DWORD secoff = dos.e_lfanew + 4 + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader;
    DWORD fileoff = 0;
    for (int i = 0; i < nt.FileHeader.NumberOfSections && i < 96; i++) {
        IMAGE_SECTION_HEADER s;
        if (!rd(f, secoff + i * sizeof s, &s, sizeof s))
            goto out;
        DWORD vs = s.Misc.VirtualSize ? s.Misc.VirtualSize : s.SizeOfRawData;
        if (rva >= s.VirtualAddress && rva < s.VirtualAddress + vs) {
            fileoff = s.PointerToRawData + (rva - s.VirtualAddress);
            break;
        }
    }
    if (!fileoff)
        goto out;
    rs = kit_alloc(rlen + 16);
    if (!rs || !rd(f, fileoff, rs, rlen))
        goto out;
    int g = find_res(rs, rlen, 14 /* RT_GROUP_ICON */, 0);
    if (g < 0)
        goto out;
    const IMAGE_RESOURCE_DATA_ENTRY *gd = (const void *)(rs + g);
    if (gd->OffsetToData < rva || gd->OffsetToData - rva + gd->Size > rlen || gd->Size < 6)
        goto out;
    BYTE *grp = rs + (gd->OffsetToData - rva);
    int id = LookupIconIdFromDirectoryEx(grp, TRUE, size, size, LR_DEFAULTCOLOR);
    if (id <= 0)
        goto out;
    int ie = find_res(rs, rlen, 3 /* RT_ICON */, (WORD)id);
    if (ie < 0)
        goto out;
    const IMAGE_RESOURCE_DATA_ENTRY *id2 = (const void *)(rs + ie);
    if (id2->OffsetToData < rva || id2->OffsetToData - rva + id2->Size > rlen)
        goto out;
    icon = CreateIconFromResourceEx(rs + (id2->OffsetToData - rva), id2->Size, TRUE, 0x00030000, size, size, 0);
out:
    if (rs)
        kit_free(rs);
    CloseHandle(f);
    return icon;
}

#define NCACHE 128
static struct {
    char path[MAX_PATH];
    int size;
    HICON icon;         /* NULL: known to have none */
    BYTE used;
} cache[NCACHE];
static int cache_next;

HICON files_program_icon(const char *path, int size)
{
    for (int i = 0; i < NCACHE; i++)
        if (cache[i].used && cache[i].size == size && !kit_stricmp(cache[i].path, path))
            return cache[i].icon;
    HICON h = load_pe_icon(path, size);
    int slot = cache_next++ % NCACHE;
    if (cache[slot].used && cache[slot].icon)
        DestroyIcon(cache[slot].icon);
    lstrcpynA(cache[slot].path, path, MAX_PATH);
    cache[slot].size = size;
    cache[slot].icon = h;
    cache[slot].used = 1;
    return h;
}
