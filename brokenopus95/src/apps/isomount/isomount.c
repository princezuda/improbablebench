/* ISOMOUNT: mounts a CD image file as a virtual CD-ROM drive.
 *   ISOMOUNT image.iso|image.cue [X:]   mount (at X:, or the first free letter)
 *   ISOMOUNT /U X:                      unmount a virtual drive
 *   ISOMOUNT                            list the CD-ROM drives */
#include "../conlib/conlib.h"
#include "sys.h"

static HANDLE hout, herr;

static void list(void)
{
    int any = 0;
    for (u32 u = 0; u < 16; u++) {
        struct inf_cdinfo i;
        memset(&i, 0, sizeof i);
        i.size = sizeof i;
        u32 r = SYSCALL(SYS_CD_INFO, u, (u32)&i);
        if ((int)r == -259)
            break;
        if (SYSERR(r) || !i.letter)
            continue;
        any = 1;
        h_printf(hout, "%c:  %-28s ", (char)i.letter, i.flags & CDI_VIRTUAL ? i.image : i.model);
        if (!(i.flags & CDI_MEDIA))
            h_printf(hout, "%s\r\n", i.flags & CDI_DOOR_OPEN ? "(tray open)" : "(no disc)");
        else
            h_printf(hout, "%-16s tracks %u-%u%s%s\r\n", i.label[0] ? i.label : "(no label)", i.first_track,
                     i.last_track, i.flags & CDI_AUDIO ? ", audio" : "", i.flags & CDI_JOLIET ? ", Joliet" : "");
    }
    if (!any)
        h_puts(hout, "No CD-ROM drives.\r\n");
}

int main(int argc, char **argv, char **envp)
{
    hout = GetStdHandle(STD_OUTPUT_HANDLE);
    herr = GetStdHandle(STD_ERROR_HANDLE);
    if (argc < 2) {
        list();
        return 0;
    }
    if (!c_stricmp(argv[1], "/?")) {
        h_puts(hout, "Mounts a CD image file as a CD-ROM drive.\r\n\r\n"
                     "ISOMOUNT image.iso|image.cue [drive:]\r\nISOMOUNT /U drive:\r\nISOMOUNT\r\n");
        return 0;
    }
    if (!c_stricmp(argv[1], "/U")) {
        if (argc < 3 || !c_isalpha(argv[2][0])) {
            h_puts(herr, "Which drive?\r\n");
            return 1;
        }
        u32 r = SYSCALL(SYS_CD_UNMOUNT, (u32)c_toupper(argv[2][0]));
        if (SYSERR(r)) {
            h_printf(herr, "%c: is not a virtual CD-ROM drive.\r\n", c_toupper(argv[2][0]));
            return 1;
        }
        h_printf(hout, "%c: unmounted.\r\n", c_toupper(argv[2][0]));
        return 0;
    }
    char full[MAX_PATH];
    if (!GetFullPathNameA(argv[1], sizeof full, full, NULL))
        c_strlcpy(full, argv[1], sizeof full);
    u32 letter = argc > 2 && c_isalpha(argv[2][0]) ? (u32)c_toupper(argv[2][0]) : 0;
    u32 r = SYSCALL(SYS_CD_MOUNT, (u32)full, letter);
    if (SYSERR(r)) {
        int e = -(int)r;
        h_printf(herr, "Cannot mount %s: %s (error %d).\r\n", full,
                 e == 2 || e == 3 ? "file not found" : e == 11 ? "not a CD image" : e == 183 ? "drive letter in use"
                                                                                           : "failed", e);
        return 1;
    }
    h_printf(hout, "%s mounted as %c:\r\n", full, (char)r);
    return 0;
}
