/*
 * Game controllers: the kernel side of the joystick interface.
 *
 * A driver registers a controller with joy_register() and reports its raw
 * axis values, buttons and hat through the joy_set_* calls (from any
 * context: everything is guarded by one IRQ-safe lock). Readers (the
 * syscalls, the DOS game port, INT 15h AH=84h) take a consistent snapshot
 * with joy_get_state(), calibrated to 0..65535.
 */
#ifndef INF_JOYSTICK_H
#define INF_JOYSTICK_H
#include "types.h"
#include "infsys.h"

#define JOY_AXIS_X 0
#define JOY_AXIS_Y 1
#define JOY_AXIS_Z 2
#define JOY_AXIS_R 3
#define JOY_AXIS_U 4
#define JOY_AXIS_V 5

/* a new controller; axes is a JOYA_* mask, rmin/rmax the raw range of each
 * axis (index JOY_AXIS_*). Returns the slot or -1 when all are taken. */
int joy_register(const char *name, const char *driver, u32 flags, u32 axes, const int *rmin, const int *rmax,
                 u32 nbuttons, u16 vendor, u16 product);
void joy_set_connected(int slot, bool on);
void joy_set_axis(int slot, int axis, int raw);
void joy_set_buttons(int slot, u32 mask, u32 bits);     /* bits under mask replace the old ones */
void joy_set_pov(int slot, u32 pov);                    /* hundredths of a degree, 0xFFFF centred */
void joy_set_devid(int slot, int devid);

/* snapshot of a slot: false when nothing is connected there */
bool joy_get_state(int slot, struct inf_joystate *out);
bool joy_get_info(int slot, struct inf_joyinfo *out);
int joy_nth_connected(int n);                           /* slot of the n-th connected controller, -1 */

/* PS/2 hook: true when the key belongs to the keypad joystick and must not
 * reach applications */
bool joy_keypad_key(u8 scan, bool ext, bool up);

void joy_init(void);            /* drivers_init: device entries */
void joy_late_init(void);       /* after the registry: settings, calibration, virtio probe */
void virtio_input_probe(bool tablet_as_joystick);

#endif
