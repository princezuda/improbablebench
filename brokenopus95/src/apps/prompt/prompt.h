/* ∞ Prompt (PROMPT.EXE): the Infinity 95 command interpreter. */
#ifndef PROMPT_H
#define PROMPT_H

#include "../conlib/conlib.h"

#define LINE_MAX_P   2048
#define MAX_ARGS     64
#define PROMPT_VERSION "4.00.950"

/* which handles the running command reads and writes */
extern HANDLE g_in, g_out, g_err;
extern int g_errorlevel;
extern int g_echo;                  /* ECHO ON / OFF */
extern volatile LONG g_break;       /* Ctrl+C seen */
extern int g_exit;                  /* EXIT: leave the interpreter */
extern int g_verify, g_breakon;
extern char g_exe[MAX_PATH];        /* our own path, for pipelines and START */
extern char g_dcwd[26][MAX_PATH];   /* current directory of every drive */

struct batch {
    char path[MAX_PATH];
    char **lines;
    int nlines;
    int pc;                         /* next line */
    char *args[MAX_ARGS];           /* %0 .. */
    int nargs;
    int shift;
    int echo_before;                /* echo state when the batch started */
    struct batch *parent;
};
extern struct batch *g_batch;

/* output */
void out(const char *s);
void outf(const char *fmt, ...);
void errf(const char *fmt, ...);
void out_nl(void);

/* main.c */
void log_command(const char *line);
void print_prompt(void);
int ask_yn(const char *question, const char *choices);     /* returns the letter chosen */
int pause_key(void);

/* line.c */
int process_line(const char *raw, int from_batch);          /* expand, echo, run */
int run_line(char *line);                                   /* already expanded */
int exec_command(char *cmd);                                /* no pipes, no redirection */
int find_program(const char *name, char *full);             /* 1 found, 2 found but not runnable */
int run_program(const char *full, const char *typed, const char *args, int wait, int newcon);
int split_args(const char *s, char **argv, int max, char *store, int storesz);
char *next_word(const char *s, char *word, int n);          /* one token, quotes removed */
void full_path(const char *in, char *out);                  /* normalised, drive-aware */
int is_internal(const char *cmd);

/* batch.c */
int batch_start(const char *path, const char *args, int is_call);
void batch_run_all(void);
int cmd_call(char *a);
int cmd_goto(char *a);
int cmd_shift(char *a);
int cmd_if(char *a);
int cmd_for(char *a);
void batch_abort_all(void);

/* files.c */
int cmd_dir(char *a);
int cmd_copy(char *a);
int cmd_move(char *a);
int cmd_ren(char *a);
int cmd_del(char *a);
int cmd_md(char *a);
int cmd_rd(char *a);
int cmd_type(char *a);
int cmd_vol(char *a);
int cmd_truename(char *a);
void print_volume(char drive);

/* misc.c */
int cmd_cd(char *a);
int cmd_drive(char d);
int cmd_echo(char *a);
int cmd_set(char *a);
int cmd_path(char *a);
int cmd_prompt(char *a);
int cmd_ver(char *a);
int cmd_date(char *a);
int cmd_time(char *a);
int cmd_exit(char *a);
int cmd_start(char *a);
int cmd_pause(char *a);
int cmd_rem(char *a);
int cmd_title(char *a);
int cmd_color(char *a);
int cmd_help(char *a);
int cmd_break(char *a);
int cmd_verify(char *a);
int cmd_cls(char *a);
int cmd_lh(char *a);
void show_help(const char *cmd);
int help_switch(const char *a);     /* "/?" given */
void cwd_of(char drive, char *out);
int set_cwd(const char *path);

#endif
