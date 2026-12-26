#ifndef USER_INPUTD_H
#define USER_INPUTD_H

#include <stdint.h>

#define INPUTD_MOUSE_SENSITIVITY_MIN 1
#define INPUTD_MOUSE_SENSITIVITY_MAX 8
#define INPUTD_MOUSE_DEVICE_DEFAULT 0u
#define INPUTD_MOUSE_DEVICE_PS2 1u
#define INPUTD_MOUSE_DEVICE_MAX 8u

int inputd_mouse_sensitivity_get(void);
int inputd_mouse_sensitivity_set(int sensitivity);
int inputd_mouse_sensitivity_get_for(uint32_t device_id);
int inputd_mouse_sensitivity_set_for(uint32_t device_id, int sensitivity);
int32_t inputd_mouse_scale_delta(int32_t delta, uint32_t device_id);

#endif
