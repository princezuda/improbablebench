#ifndef INF_INPUT_H
#define INF_INPUT_H
#include "types.h"

#include "infsys.h"   /* struct input_event and its constants are part of the syscall ABI */

#define IEV_KEY INF_IEV_KEY
#define IEV_MOUSE INF_IEV_MOUSE
#define IEF_UP INF_IEF_UP
#define IEF_EXTENDED INF_IEF_EXTENDED
#define IEF_REPEAT INF_IEF_REPEAT
#define IEF_SETPOS INF_IEF_SETPOS
#define MB_LEFT INF_MB_LEFT
#define MB_RIGHT INF_MB_RIGHT
#define MB_MIDDLE INF_MB_MIDDLE
#define MOD_SHIFT INF_MOD_SHIFT
#define MOD_CTRL INF_MOD_CTRL
#define MOD_ALT INF_MOD_ALT
#define MOD_CAPS INF_MOD_CAPS
#define MOD_NUM INF_MOD_NUM
#define MOD_SCROLL INF_MOD_SCROLL

void input_init(void);
void input_push(struct input_event *e);
int input_read(struct input_event *out, int max, u32 timeout_ms);
void input_mouse_move(int dx, int dy, int wheel, u32 buttons, bool absolute, int ax, int ay);
void input_cursor_set(int x, int y);
void input_key(u8 scancode, bool extended, bool up);
u16 input_mods(void);
extern u8 key_down[256];
extern volatile int mouse_x, mouse_y;
extern u32 mouse_buttons;
extern struct kobj *input_obj;
extern struct kobj *sas_obj;            /* Ctrl+Alt+Del */
extern volatile u32 sas_count;
void ps2_init(void);
bool vmmouse_active(void);

#endif
