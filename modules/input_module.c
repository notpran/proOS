#include <stdint.h>

#include "../kernel/user/inputd.h"

/* Shared input policy is linked into the kernel; source drivers remain KMDs. */
static volatile int default_sensitivity = 2;
static volatile uint8_t device_sensitivity[INPUTD_MOUSE_DEVICE_MAX + 1u];

int inputd_mouse_sensitivity_get(void)
{
    return default_sensitivity;
}

int inputd_mouse_sensitivity_set(int sensitivity)
{
    if (sensitivity < INPUTD_MOUSE_SENSITIVITY_MIN ||
        sensitivity > INPUTD_MOUSE_SENSITIVITY_MAX)
        return -1;
    default_sensitivity = sensitivity;
    return 0;
}

int inputd_mouse_sensitivity_get_for(uint32_t device_id)
{
    if (device_id > INPUTD_MOUSE_DEVICE_MAX ||
        device_id == INPUTD_MOUSE_DEVICE_DEFAULT ||
        device_sensitivity[device_id] == 0)
        return default_sensitivity;
    return device_sensitivity[device_id];
}

int inputd_mouse_sensitivity_set_for(uint32_t device_id, int sensitivity)
{
    if (device_id == INPUTD_MOUSE_DEVICE_DEFAULT)
        return inputd_mouse_sensitivity_set(sensitivity);
    if (device_id > INPUTD_MOUSE_DEVICE_MAX)
        return -1;
    if (sensitivity == 0)
    {
        device_sensitivity[device_id] = 0;
        return 0;
    }
    if (sensitivity < INPUTD_MOUSE_SENSITIVITY_MIN ||
        sensitivity > INPUTD_MOUSE_SENSITIVITY_MAX)
        return -1;
    device_sensitivity[device_id] = (uint8_t)sensitivity;
    return 0;
}

int32_t inputd_mouse_scale_delta(int32_t delta, uint32_t device_id)
{
    int64_t scaled = (int64_t)delta * inputd_mouse_sensitivity_get_for(device_id);
    if (scaled < INT32_MIN)
        return INT32_MIN;
    if (scaled > INT32_MAX)
        return INT32_MAX;
    return (int32_t)scaled;
}
