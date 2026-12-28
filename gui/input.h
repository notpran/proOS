#ifndef GUI_INPUT_H
#define GUI_INPUT_H

#include <stdint.h>

typedef enum
{
    GUI_INPUT_NONE = 0,
    GUI_INPUT_MOUSE_MOVE,
    GUI_INPUT_MOUSE_BUTTON_DOWN,
    GUI_INPUT_MOUSE_BUTTON_UP,
    GUI_INPUT_MOUSE_SCROLL,
    GUI_INPUT_KEY_DOWN,
    GUI_INPUT_KEY_UP
} gui_input_type_t;

typedef struct
{
    gui_input_type_t type;
    int32_t x;
    int32_t y;
    uint32_t code;
    uint32_t buttons;
    uint32_t flags;
    uint32_t ch;
} gui_input_event_t;

#define GUI_INPUT_FLAG_REPEAT 0x00000001u
#define GUI_MOUSE_BUTTON_COUNT 5u
#define GUI_MOUSE_BUTTON_CODE_LEFT 1u

#define GUI_INPUT_IPC_TYPE 0x47554901u

#define GUI_KEY_ARROW_UP 0x80u
#define GUI_KEY_ARROW_DOWN 0x81u
#define GUI_KEY_ARROW_LEFT 0x82u
#define GUI_KEY_ARROW_RIGHT 0x83u
#define GUI_KEY_PAGE_UP 0x84u
#define GUI_KEY_PAGE_DOWN 0x85u
#define GUI_KEY_HOME 0x86u
#define GUI_KEY_END 0x87u
#define GUI_KEY_DELETE 0x88u
#define GUI_KEY_F2 0x89u
#define GUI_KEY_F10 0x8Au
#define GUI_KEY_F1 0x8Bu
#define GUI_KEY_F11 0x8Cu
#define GUI_KEY_F12 0x8Du
#define GUI_KEY_ESCAPE 0x01u

#endif
