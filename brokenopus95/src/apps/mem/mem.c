/* MEM: displays the amount of used and free memory.
 *   MEM [/C] [/D] [/F]   (the switches are accepted; one report is shown) */
#include "../conlib/conlib.h"
#undef MB_RIGHT
#undef MOD_SHIFT
#undef MOD_ALT
#include "infsys.h"

static void mem_status(struct inf_memstatus *ms)
{
    unsigned args[12] = { (unsigned)ms };
    unsigned r;
    __asm__ volatile("int $0x2e" : "=a"(r) : "a"(SYS_MEMORY_STATUS), "d"(args) : "memory", "ecx");
    (void)r;
}

static const char *k(u64 kb, char *buf)
{
    char n[32];
    fmt_commas(kb, n);
    rtl_snprintf(buf, 40, "%sK", n);
    return buf;
}

int main(int argc, char **argv, char **envp)
{
    HANDLE hout = GetStdHandle(STD_OUTPUT_HANDLE);
    for (int i = 1; i < argc; i++)
        if (argv[i][0] == '/' && argv[i][1] == '?') {
            h_puts(hout, "Displays the amount of used and free memory in your system.\r\n\r\nMEM [/C] [/D] [/F]\r\n");
            return 0;
        }
    struct inf_memstatus ms;
    memset(&ms, 0, sizeof ms);
    mem_status(&ms);
    MEMORYSTATUS gs;
    memset(&gs, 0, sizeof gs);
    gs.dwLength = sizeof gs;
    GlobalMemoryStatus(&gs);
    char a[40], b[40], c[40];
    u64 used = ms.total_kb > ms.free_kb ? ms.total_kb - ms.free_kb : 0;
    h_puts(hout, "\r\nMemory Type          Total        Used        Free\r\n");
    h_puts(hout, "----------------  ----------  ----------  ----------\r\n");
    h_printf(hout, "%-16s  %10s  %10s  %10s\r\n", "Conventional", "640K", "0K", "640K");
    h_printf(hout, "%-16s  %10s  %10s  %10s\r\n", "Extended (RAM)", k(ms.total_kb, a), k(used, b), k(ms.free_kb, c));
    h_puts(hout, "----------------  ----------  ----------  ----------\r\n");
    h_printf(hout, "%-16s  %10s  %10s  %10s\r\n\r\n", "Total memory", k(ms.total_kb + 640, a), k(used, b),
             k(ms.free_kb + 640, c));
    h_printf(hout, "Kernel heap in use            %10s\r\n", k(ms.heap_kb, a));
    h_printf(hout, "Committed by this program     %10s\r\n", k(ms.committed_kb, a));
    h_printf(hout, "Memory load                   %9u%%\r\n\r\n", (unsigned)gs.dwMemoryLoad);
    char n1[32];
    h_printf(hout, "Largest executable program size  %10s (%s bytes)\r\n", k(ms.free_kb, a),
             fmt_commas((u64)ms.free_kb * 1024, n1));
    h_puts(hout, "Infinity 95 is resident in protected memory.\r\n");
    return 0;
}
