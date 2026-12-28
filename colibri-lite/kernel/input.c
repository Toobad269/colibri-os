/* Colibri Lite -- keyboard and mouse: the queue of key presses and mouse
   moves, the German layout and the rules (Ctrl+Alt+Del, F8). Where the
   bytes come from is the processor's part: PS/2 on PCs
   (arch/x86_64/ps2.c), the serial port on the Raspberry Pi for now. */
#include "kernel.h"

/* --- Queue ------------------------------------------------------------- */
#define INPUT_QUEUE_LEN 128
static InputEvent input_queue[INPUT_QUEUE_LEN];
static volatile int input_head, input_tail;

static void input_enqueue(InputEvent *e) {
    int n = (input_tail + 1) % INPUT_QUEUE_LEN;
    if (n == input_head) return;        /* full: drop it instead of hanging */
    input_queue[input_tail] = *e;
    input_tail = n;
}

int input_pending(void) { return input_head != input_tail; }

int input_poll(InputEvent *e) {
    if (input_head == input_tail) return 0;
    *e = input_queue[input_head];
    input_head = (input_head + 1) % INPUT_QUEUE_LEN;
    return 1;
}

/* --- Keyboard (German layout, scancode set 1) -------------------------- */
static const u16 keymap_normal[128] = {
    0, K_ESC, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0xDF, 0xB4, K_BACKSPACE, K_TAB,
    'q', 'w', 'e', 'r', 't', 'z', 'u', 'i', 'o', 'p', 0xFC, '+', K_ENTER, 0, 'a', 's',
    'd', 'f', 'g', 'h', 'j', 'k', 'l', 0xF6, 0xE4, '^', 0, '#', 'y', 'x', 'c', 'v',
    'b', 'n', 'm', ',', '.', '-', 0, '*', 0, ' ', 0, K_F1, K_F2, K_F3, K_F4, K_F5,
    K_F6, K_F7, K_F8, K_F9, K_F10, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', ',', 0, 0, '<', K_F11, K_F12,
};
static const u16 keymap_shift[128] = {
    0, K_ESC, '!', '"', 0xA7, '$', '%', '&', '/', '(', ')', '=', '?', '`', K_BACKSPACE, K_TAB,
    'Q', 'W', 'E', 'R', 'T', 'Z', 'U', 'I', 'O', 'P', 0xDC, '*', K_ENTER, 0, 'A', 'S',
    'D', 'F', 'G', 'H', 'J', 'K', 'L', 0xD6, 0xC4, 0xB0, 0, '\'', 'Y', 'X', 'C', 'V',
    'B', 'N', 'M', ';', ':', '_', 0, '*', 0, ' ', 0, K_F1, K_F2, K_F3, K_F4, K_F5,
    K_F6, K_F7, K_F8, K_F9, K_F10, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
    '2', '3', '0', ',', 0, 0, '>', K_F11, K_F12,
};

static int kbd_ctrl, kbd_alt, kbd_altgr, kbd_shift_l, kbd_shift_r, kbd_e0;

/* F8 held for 5 seconds opens the emergency console (checked by the compositor) */
static u64 f8_down_since;
void input_f8(int down) {
    if (!down) f8_down_since = 0;
    else if (!f8_down_since) f8_down_since = ticks ? ticks : 1;
}
int input_f8_held_ms(void) { return f8_down_since ? (int)(ticks - f8_down_since) : 0; }

static int altgr_char(int sc) {
    switch (sc) {
    case 0x10: return '@';
    case 0x12: return 0x20AC;           /* Euro */
    case 0x08: return '{';
    case 0x09: return '[';
    case 0x0A: return ']';
    case 0x0B: return '}';
    case 0x0C: return '\\';
    case 0x1B: return '~';
    case 0x56: return '|';
    case 0x32: return 0xB5;
    }
    return 0;
}

/* One byte of a PS/2 "set 1" scancode -- from the PS/2 port, or translated
   by the USB driver, so both kinds of keyboard share all the rules below */
void input_scancode(int sc) {
    int released, key = 0;
    InputEvent e;
    if (sc == 0xE0) { kbd_e0 = 1; return; }
    released = sc & 0x80;
    sc &= 0x7F;
    if (kbd_e0) {
        kbd_e0 = 0;
        if (sc == 0x1D) { kbd_ctrl = !released; return; }
        if (sc == 0x38) { kbd_altgr = !released; return; }
        if (sc == 0x2A || sc == 0x36) return;   /* fake shift messages */
        if (released) return;
        switch (sc) {
        case 0x48: key = K_UP; break;
        case 0x50: key = K_DOWN; break;
        case 0x4B: key = K_LEFT; break;
        case 0x4D: key = K_RIGHT; break;
        case 0x53: key = K_DELETE; break;
        case 0x47: key = K_HOME; break;
        case 0x4F: key = K_END; break;
        case 0x1C: key = K_ENTER; break;
        case 0x35: key = '/'; break;
        case 0x5B: case 0x5C: key = K_SUPER; break;
        case 0x49: key = K_PAGE_UP; break;
        case 0x51: key = K_PAGE_DOWN; break;
        default: return;
        }
    } else {
        if (sc == 0x1D) { kbd_ctrl = !released; return; }
        if (sc == 0x38) { kbd_alt = !released; return; }
        if (sc == 0x2A) { kbd_shift_l = !released; return; }
        if (sc == 0x36) { kbd_shift_r = !released; return; }
        if (sc == 0x42) input_f8(!released);
        if (released) return;
        if (kbd_altgr) key = altgr_char(sc);
        if (!key) key = (kbd_shift_l || kbd_shift_r) ? keymap_shift[sc] : keymap_normal[sc];
        if (!key) return;
    }
    /* Ctrl+Alt+Del: restart immediately, no matter what is running */
    if (key == K_DELETE && kbd_ctrl && kbd_alt) reboot();
    memset(&e, 0, sizeof(e));
    e.type = IN_KEY;
    e.key = key;
    e.ctrl = kbd_ctrl;
    e.alt = kbd_alt;
    e.shift = kbd_shift_l || kbd_shift_r;
    input_enqueue(&e);
}

/* a key from somewhere other than PS/2 (the Pi's serial console) */
void input_key_event(int key, int ctrl, int alt, int shift) {
    InputEvent e;
    if (key == K_DELETE && ctrl && alt) reboot();
    memset(&e, 0, sizeof(e));
    e.type = IN_KEY;
    e.key = key;
    e.ctrl = ctrl;
    e.alt = alt;
    e.shift = shift;
    input_enqueue(&e);
}

void input_mouse_event(int dx, int dy, int buttons, int wheel) {
    InputEvent e;
    memset(&e, 0, sizeof(e));
    e.type = IN_MOUSE;
    e.dx = dx;
    e.dy = dy;
    e.buttons = buttons;
    e.wheel = wheel;
    e.ctrl = kbd_ctrl;
    e.alt = kbd_alt;
    e.shift = kbd_shift_l || kbd_shift_r;
    input_enqueue(&e);
}
