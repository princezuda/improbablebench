/* IMAMOUNT: virtual floppy disk drives from .ima / .img image files.
 *   IMAMOUNT image.ima [A:|B:] [/R]   put the image in a virtual drive (A: or B:, else the
 *                                     first free one); a drive that already holds an image
 *                                     gets the new one instead - a disk swap, which programs
 *                                     see as a disk change. /R write-protects the disk.
 *   IMAMOUNT /E drive:                take the disk out (the drive stays, empty)
 *   IMAMOUNT /U drive:                remove a virtual drive
 *   IMAMOUNT                          list the floppy drives */
#include "../conlib/conlib.h"
#include "sys.h"

static HANDLE hout, herr;

static const char *type_name(unsigned t)
{
    switch (t) {
    case 1: return "5.25\" 360 KB";
    case 2: return "5.25\" 1.2 MB";
    case 3: return "3.5\" 720 KB";
    case 5: return "3.5\" 2.88 MB";
    default: return "3.5\" 1.44 MB";
    }
}

static void list(void)
{
    int any = 0;
    for (u32 u = 0; u < 4; u++) {
        struct inf_fdinfo i;
        memset(&i, 0, sizeof i);
        i.size = sizeof i;
        u32 r = SYSCALL(SYS_FD_INFO, u, (u32)&i);
        if ((int)r == -259)
            break;
        if (SYSERR(r) || !i.letter)
            continue;
        any = 1;
        h_printf(hout, "%c:  %-14s ", (char)i.letter, type_name(i.type));
        if (i.flags & FDI_VIRTUAL)
            h_printf(hout, "virtual  ");
        else
            h_printf(hout, "drive    ");
        if (!(i.flags & FDI_MEDIA))
            h_printf(hout, "(no disk)\r\n");
        else if (!(i.flags & FDI_FORMATTED))
            h_printf(hout, "%s(unformatted disk)\r\n", i.image[0] ? i.image : "");
        else
            h_printf(hout, "%s%s%u KB, %u/%u/%u%s\r\n", i.image, i.image[0] ? "  " : "", i.sectors / 2, i.cyls,
                     i.heads, i.spt, i.flags & FDI_READONLY ? ", write protected" : "");
    }
    if (!any)
        h_puts(hout, "No floppy disk drives.\r\n");
}

/* "A:" or "A" */
static int drive_arg(const char *a)
{
    if (!a || !c_isalpha(a[0]) || (a[1] && (a[1] != ':' || a[2])))
        return 0;
    return c_toupper(a[0]);
}

int main(int argc, char **argv, char **envp)
{
    (void)envp;
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    herr = GetStdHandle(STD_ERROR_HANDLE);
    if (argc < 2) {
        list();
        return 0;
    }
    if (!c_stricmp(argv[1], "/?")) {
        h_puts(hout, "Puts a floppy disk image in a virtual floppy disk drive.\r\n\r\n"
                     "IMAMOUNT image.ima [drive:] [/R]   insert (or swap) a disk; /R write protected\r\n"
                     "IMAMOUNT /E drive:                 eject the disk\r\n"
                     "IMAMOUNT /U drive:                 remove the virtual drive\r\n"
                     "IMAMOUNT                           list the floppy drives\r\n");
        return 0;
    }
    if (!c_stricmp(argv[1], "/E") || !c_stricmp(argv[1], "/U")) {
        int d = drive_arg(argc > 2 ? argv[2] : NULL);
        if (!d) {
            h_puts(herr, "Which drive?\r\n");
            return 1;
        }
        int eject = !c_stricmp(argv[1], "/E");
        u32 r = SYSCALL(eject ? SYS_FD_EJECT : SYS_FD_UNMOUNT, (u32)d);
        if (SYSERR(r)) {
            h_printf(herr, "%c: is not a virtual floppy disk drive.\r\n", d);
            return 1;
        }
        h_printf(hout, eject ? "The disk in %c: was ejected.\r\n" : "%c: removed.\r\n", d);
        return 0;
    }
    const char *img = NULL;
    int d = 0;
    u32 flags = 0;
    for (int i = 1; i < argc; i++) {
        if (!c_stricmp(argv[i], "/R"))
            flags |= FDM_READONLY;
        else if (drive_arg(argv[i]))
            d = drive_arg(argv[i]);
        else if (!img)
            img = argv[i];
    }
    if (!img) {
        h_puts(herr, "Which image?\r\n");
        return 1;
    }
    char full[MAX_PATH];
    if (!GetFullPathNameA(img, sizeof full, full, NULL))
        c_strlcpy(full, img, sizeof full);
    u32 r = SYSCALL(SYS_FD_MOUNT, (u32)full, (u32)d, flags);
    if (SYSERR(r)) {
        int e = -(int)r;
        h_printf(herr, "Cannot mount %s: %s (error %d).\r\n", full,
                 e == 2 || e == 3 ? "file not found" : e == 11 ? "not a floppy disk image"
                 : e == 183 ? "that letter belongs to a floppy drive" : e == 15 ? "use A: or B:"
                 : e == 4 ? "both floppy letters are in use" : "failed", e);
        return 1;
    }
    h_printf(hout, "%s is in drive %c:%s\r\n", full, (char)r, flags & FDM_READONLY ? " (write protected)" : "");
    return 0;
}
