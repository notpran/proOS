#ifndef USER_INPUTD_H
#define USER_INPUTD_H

#define INPUTD_MOUSE_SENSITIVITY_MIN 1
#define INPUTD_MOUSE_SENSITIVITY_MAX 8

int inputd_mouse_sensitivity_get(void);
int inputd_mouse_sensitivity_set(int sensitivity);

#endif
