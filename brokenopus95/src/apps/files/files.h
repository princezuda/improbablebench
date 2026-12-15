/* Infinity Files (FILES.EXE): shared declarations. */
#ifndef FILES_H
#define FILES_H
#include "../../win32/infimg/appkit/kit.h"

#define WM_APP_SEARCHHIT (WM_APP + 1)   /* lParam: fentry* (the receiver owns it) */
#define WM_APP_SEARCHDONE (WM_APP + 2)  /* wParam: number of folders searched, lParam: generation */
#define WM_APP_REFRESH (WM_APP + 3)     /* a file operation finished */
#define WM_APP_PROGRESS (WM_APP + 4)
#define WM_APP_ASK (WM_APP + 5)          /* worker -> UI: wParam flags, lParam text; returns the answer */
#define WM_APP_OPDONE (WM_APP + 6)
#define WM_APP_SEARCHDIR (WM_APP + 7)   /* lParam: folder being searched (heap string) */

/* the CF_HDROP clipboard block (the standard DROPFILES layout, 20 bytes) */
typedef struct {
    DWORD pFiles;               /* offset of the file list */
    POINT pt;
    BOOL fNC;
    BOOL fWide;
} DROPFILES_;
#define DROPFILES DROPFILES_

/* one entry in a folder view or a search result */
typedef struct {
    char name[MAX_PATH];
    char folder[MAX_PATH];      /* search results: containing folder */
    DWORD attr;
    DWORD size_lo, size_hi;
    FILETIME mtime;
    int kind;                   /* KI_* */
    int drive;                  /* My Computer entries: 'C' etc., else 0 */
    DWORD gen;                  /* search generation */
} fentry;

/* file operations run on a worker thread with a progress window */
enum { OP_COPY = 1, OP_MOVE, OP_DELETE };
void fileop_start(HWND owner, int type, char **src, int nsrc, const char *dest);
BOOL fileop_busy(void);

HICON files_program_icon(const char *path, int size);

#endif
