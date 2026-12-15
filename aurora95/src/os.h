#pragma once
typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef signed char i8;
typedef signed short i16;
typedef signed int i32;
typedef __SIZE_TYPE__ usize;
#ifndef NULL
#define NULL ((void*)0)
#endif
#define PACKED __attribute__((packed))
void *memset(void*,int,usize);
void *memcpy(void*,const void*,usize);
void *memmove(void*,const void*,usize);
int memcmp(const void*,const void*,usize);
usize strlen(const char*);
int strcmp(const char*,const char*);
int ieq(const char*,const char*); // ASCII case insensitive equality
int contains(const char*,const char*); // case insensitive
void copy(char *dst,const char *src,int cap);
void fmt(char *dst,int cap,const char *format,...); // %d %u %s %c %x %08x %%
extern volatile u32 ticks; // 100 Hz
void trace(const char*line); // serial+log
void dos_log(const char*line); // serial+DOS log
int log_count(int dos); // 0 system,1 DOS,2 fault
const char *log_line(int dos,int index); // zero-based oldest first
#ifndef HOST
static inline void outb(u16 p,u8 v){__asm__ volatile("outb %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline u8 inb(u16 p){u8 v;__asm__ volatile("inb %1,%0":"=a"(v):"Nd"(p):"memory");return v;}
static inline void outw(u16 p,u16 v){__asm__ volatile("outw %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline u16 inw(u16 p){u16 v;__asm__ volatile("inw %1,%0":"=a"(v):"Nd"(p):"memory");return v;}
static inline void outl(u16 p,u32 v){__asm__ volatile("outl %0,%1"::"a"(v),"Nd"(p):"memory");}
static inline u32 inl(u16 p){u32 v;__asm__ volatile("inl %1,%0":"=a"(v):"Nd"(p):"memory");return v;}
#endif

// One instance per id. All drawing is clipped and relative to client origin.
// For EV_DRAW use w,h. For EV_KEY a=ASCII or enum, b=modifiers.
// EV_DOWN/MOVE/UP a=x b=y c=button mask (1 left,2 right,0 released)
// EV_MOVE only while dragging, coords may be outside. EV_WHEEL a=rows (+down).
// EV_OPEN a=file ID or -1, b=1 if window newly opened. EV_TICK ~100Hz
// even when minimized, use ticks for timing. call dirty() when EV_TICK changes UI.
// EV_CLOSE cleanup. Only draw during EV_DRAW. Keyboard qwerty.
enum {FILES,BIN,NOTES,PAINT,PULSE,RELAY,AURORA,BASIC,DOS,DEVICES,WEB,TASKS,THEMES,RUN,LOGS,POWER,ABOUT,NATIVE,APP_COUNT};
enum {EV_OPEN,EV_DRAW,EV_KEY,EV_DOWN,EV_MOVE,EV_UP,EV_WHEEL,EV_TICK,EV_CLOSE};
enum {K_LEFT=256,K_RIGHT,K_UP,K_DOWN,K_HOME,K_END,K_PGUP,K_PGDN,K_DEL,K_INS,K_F1,K_F2,K_F3,K_F4,K_F5,K_F6,K_F7,K_F8,K_F9,K_F10,K_F11,K_F12};
enum {SHIFT=1,CTRL=2,ALT=4}; // ctrl+letter gives lowercase ASCII plus CTRL
#define EVENT_ARGS int id,int ev,int a,int b,int c,int w,int h
void apps_event(EVENT_ARGS); // NOTES PAINT PULSE RELAY AURORA
void files_event(EVENT_ARGS); // FILES BIN
void basic_event(EVENT_ARGS);
void dos_event(EVENT_ARGS);
void devices_event(EVENT_ARGS);
void web_event(EVENT_ARGS);
void launch(int id,int file);
void close_app(int id);
int open_file(int file); // 1 success
int run(const char *command); // 1 success (app name or path)
const char *app_name(int id);
int app_open(int id);
void dirty(void);
void status(const char*msg); // transient taskbar
// RGB hex, fixed CP437 8x16 cell, no background fill
#define FACE 0xc0c0c0
#define WHITE 0xffffff
#define BLACK 0
#define NAVY 0x000080
extern u32 accent;
void rect(int x,int y,int w,int h,u32 rgb);
void pixel(int x,int y,u32 rgb);
void line(int x,int y,int x2,int y2,u32 rgb);
void glyph(int x,int y,u8 ch,u32 rgb);
void text(int x,int y,const char*s,u32 rgb);
void bevel(int x,int y,int w,int h,int sunken); // fills FACE
void button(int x,int y,int w,int h,const char*label,int down);
void clip(int x,int y,int w,int h); // intersects client; reset via clip(0,0,w,h)
// default client 512x336 for ALL, can maximize to >=632x414; 640x480 min display
#define ROOT 0
#define APPS 1
#define DOCS 2
#define WINAPPS 3
#define RECYCLE 4
#define MAX_FILES 160
#define MAX_NAME 40
#define MAX_PATH 256
#define MAX_DATA 32768
typedef struct {int used,dir,parent,size; char name[MAX_NAME];} File;
extern File files[MAX_FILES];
void fs_init(void);
int fs_find(int parent,const char*name); // -1 error
int fs_resolve(int cwd,const char*path); // -1 error
void fs_path(int f,char *buf,int cap);
int fs_create(int parent,const char*name,int dir); // ID or -1
const u8 *fs_data(int f); // file contents NUL padded
int fs_write(int f,const void*data,int size); // 1 success / 0 fail
int fs_delete(int f); // recycle, permanent inside bin
int fs_restore(int f);
int fs_move(int f,int parent,const char*newname);
int fs_copy(int f,int parent,const char*newname); // ID or -1
const char *reg_get(const char*key); // "" if missing
int reg_set(const char*key,const char*val); // 1 success
void devices_init(void);
void device_irq(int irq); // 5,6,7 unmasked, DMA 0x80000..8FFFF reserved
void devices_tick(void); // main loop
void beep(int hz,int ms);
void adlib(int hz,int ms);
int pcm(const u8*data,int len,int rate); // unsigned 8 mono, returns 1 success
int floppy_read(u32 lba,void*dst); // 512 bytes, 1 success
int cd_read(u32 lba,void*dst); // 2048 bytes, 1 success
void power(int restart); // 0 shutdown 1 restart
void net_init(void);
void net_tick(void);
const char *net_status(void);
int net_ping(const char*host); // 1 queued
void net_report(const char*line); // DOS implements
void basic_init(void); // seed sample files after fs_init
int net_dns(const char *host);
u32 pe_load(int file,u8 *mem);
u32 pe_import(const char*dll,const char*name);
int persist_load(void);
int persist_save(void);
const char *net_config(void);
void fallback_font(u8 font[256][16]);
int fat_import(const char*path,int destFolder);
const char *fat_status(void);
