#include "termkeys-int.h"

#define K(id, nm, pua, lk, lv) [(id) - TK_KEY_BASE] = { nm, pua, lk, lv }
#define FK(n, pua, lk, lv) K(TK_K_F1 + (n)-1, "f" #n, pua, lk, lv)

const tk_kdef_t tk_kdefs[TK_KEY_COUNT] = {
    K(TK_K_INSERT, "insert", 0, LK_TILDE, 2),
    K(TK_K_DELETE, "delete", 0, LK_TILDE, 3),
    K(TK_K_LEFT, "left", 0, LK_LETTER, 'D'),
    K(TK_K_RIGHT, "right", 0, LK_LETTER, 'C'),
    K(TK_K_UP, "up", 0, LK_LETTER, 'A'),
    K(TK_K_DOWN, "down", 0, LK_LETTER, 'B'),
    K(TK_K_PAGE_UP, "page_up", 0, LK_TILDE, 5),
    K(TK_K_PAGE_DOWN, "page_down", 0, LK_TILDE, 6),
    K(TK_K_HOME, "home", 0, LK_LETTER, 'H'),
    K(TK_K_END, "end", 0, LK_LETTER, 'F'),
    FK(1, 0, LK_SS3, 'P'),
    FK(2, 0, LK_SS3, 'Q'),
    FK(3, 0, LK_F3, 13),
    FK(4, 0, LK_SS3, 'S'),
    FK(5, 0, LK_TILDE, 15),
    FK(6, 0, LK_TILDE, 17),
    FK(7, 0, LK_TILDE, 18),
    FK(8, 0, LK_TILDE, 19),
    FK(9, 0, LK_TILDE, 20),
    FK(10, 0, LK_TILDE, 21),
    FK(11, 0, LK_TILDE, 23),
    FK(12, 0, LK_TILDE, 24),
    FK(13, 57376, LK_TILDE, 25),
    FK(14, 57377, LK_TILDE, 26),
    FK(15, 57378, LK_TILDE, 28),
    FK(16, 57379, LK_NONE, 0),
    FK(17, 57380, LK_TILDE, 31),
    FK(18, 57381, LK_TILDE, 32),
    FK(19, 57382, LK_TILDE, 33),
    FK(20, 57383, LK_TILDE, 34),
    FK(21, 57384, LK_NONE, 0),
    FK(22, 57385, LK_NONE, 0),
    FK(23, 57386, LK_NONE, 0),
    FK(24, 57387, LK_NONE, 0),
    FK(25, 57388, LK_NONE, 0),
    FK(26, 57389, LK_NONE, 0),
    FK(27, 57390, LK_NONE, 0),
    FK(28, 57391, LK_NONE, 0),
    FK(29, 57392, LK_NONE, 0),
    FK(30, 57393, LK_NONE, 0),
    FK(31, 57394, LK_NONE, 0),
    FK(32, 57395, LK_NONE, 0),
    FK(33, 57396, LK_NONE, 0),
    FK(34, 57397, LK_NONE, 0),
    FK(35, 57398, LK_NONE, 0),
    K(TK_K_CAPS_LOCK, "caps_lock", 57358, LK_NONE, 0),
    K(TK_K_SCROLL_LOCK, "scroll_lock", 57359, LK_NONE, 0),
    K(TK_K_NUM_LOCK, "num_lock", 57360, LK_NONE, 0),
    K(TK_K_PRINT_SCREEN, "print_screen", 57361, LK_NONE, 0),
    K(TK_K_PAUSE, "pause", 57362, LK_NONE, 0),
    K(TK_K_MENU, "menu", 57363, LK_TILDE, 29),
    K(TK_K_KP_0, "kp_0", 57399, LK_NONE, 0),
    K(TK_K_KP_1, "kp_1", 57400, LK_NONE, 0),
    K(TK_K_KP_2, "kp_2", 57401, LK_NONE, 0),
    K(TK_K_KP_3, "kp_3", 57402, LK_NONE, 0),
    K(TK_K_KP_4, "kp_4", 57403, LK_NONE, 0),
    K(TK_K_KP_5, "kp_5", 57404, LK_NONE, 0),
    K(TK_K_KP_6, "kp_6", 57405, LK_NONE, 0),
    K(TK_K_KP_7, "kp_7", 57406, LK_NONE, 0),
    K(TK_K_KP_8, "kp_8", 57407, LK_NONE, 0),
    K(TK_K_KP_9, "kp_9", 57408, LK_NONE, 0),
    K(TK_K_KP_DECIMAL, "kp_decimal", 57409, LK_NONE, 0),
    K(TK_K_KP_DIVIDE, "kp_divide", 57410, LK_NONE, 0),
    K(TK_K_KP_MULTIPLY, "kp_multiply", 57411, LK_NONE, 0),
    K(TK_K_KP_SUBTRACT, "kp_subtract", 57412, LK_NONE, 0),
    K(TK_K_KP_ADD, "kp_add", 57413, LK_NONE, 0),
    K(TK_K_KP_ENTER, "kp_enter", 57414, LK_NONE, 0),
    K(TK_K_KP_EQUAL, "kp_equal", 57415, LK_NONE, 0),
    K(TK_K_KP_SEPARATOR, "kp_separator", 57416, LK_NONE, 0),
    K(TK_K_KP_LEFT, "kp_left", 57417, LK_NONE, 0),
    K(TK_K_KP_RIGHT, "kp_right", 57418, LK_NONE, 0),
    K(TK_K_KP_UP, "kp_up", 57419, LK_NONE, 0),
    K(TK_K_KP_DOWN, "kp_down", 57420, LK_NONE, 0),
    K(TK_K_KP_PAGE_UP, "kp_page_up", 57421, LK_NONE, 0),
    K(TK_K_KP_PAGE_DOWN, "kp_page_down", 57422, LK_NONE, 0),
    K(TK_K_KP_HOME, "kp_home", 57423, LK_NONE, 0),
    K(TK_K_KP_END, "kp_end", 57424, LK_NONE, 0),
    K(TK_K_KP_INSERT, "kp_insert", 57425, LK_NONE, 0),
    K(TK_K_KP_DELETE, "kp_delete", 57426, LK_NONE, 0),
    K(TK_K_KP_BEGIN, "kp_begin", 57427, LK_LETTER, 'E'),
    K(TK_K_MEDIA_PLAY, "media_play", 57428, LK_NONE, 0),
    K(TK_K_MEDIA_PAUSE, "media_pause", 57429, LK_NONE, 0),
    K(TK_K_MEDIA_PLAY_PAUSE, "media_play_pause", 57430, LK_NONE, 0),
    K(TK_K_MEDIA_REVERSE, "media_reverse", 57431, LK_NONE, 0),
    K(TK_K_MEDIA_STOP, "media_stop", 57432, LK_NONE, 0),
    K(TK_K_MEDIA_FAST_FORWARD, "media_fast_forward", 57433, LK_NONE, 0),
    K(TK_K_MEDIA_REWIND, "media_rewind", 57434, LK_NONE, 0),
    K(TK_K_MEDIA_TRACK_NEXT, "media_track_next", 57435, LK_NONE, 0),
    K(TK_K_MEDIA_TRACK_PREVIOUS, "media_track_previous", 57436, LK_NONE, 0),
    K(TK_K_MEDIA_RECORD, "media_record", 57437, LK_NONE, 0),
    K(TK_K_LOWER_VOLUME, "lower_volume", 57438, LK_NONE, 0),
    K(TK_K_RAISE_VOLUME, "raise_volume", 57439, LK_NONE, 0),
    K(TK_K_MUTE_VOLUME, "mute_volume", 57440, LK_NONE, 0),
    K(TK_K_LEFT_SHIFT, "left_shift", 57441, LK_NONE, 0),
    K(TK_K_LEFT_CONTROL, "left_control", 57442, LK_NONE, 0),
    K(TK_K_LEFT_ALT, "left_alt", 57443, LK_NONE, 0),
    K(TK_K_LEFT_SUPER, "left_super", 57444, LK_NONE, 0),
    K(TK_K_LEFT_HYPER, "left_hyper", 57445, LK_NONE, 0),
    K(TK_K_LEFT_META, "left_meta", 57446, LK_NONE, 0),
    K(TK_K_RIGHT_SHIFT, "right_shift", 57447, LK_NONE, 0),
    K(TK_K_RIGHT_CONTROL, "right_control", 57448, LK_NONE, 0),
    K(TK_K_RIGHT_ALT, "right_alt", 57449, LK_NONE, 0),
    K(TK_K_RIGHT_SUPER, "right_super", 57450, LK_NONE, 0),
    K(TK_K_RIGHT_HYPER, "right_hyper", 57451, LK_NONE, 0),
    K(TK_K_RIGHT_META, "right_meta", 57452, LK_NONE, 0),
    K(TK_K_ISO_LEVEL3_SHIFT, "iso_level3_shift", 57453, LK_NONE, 0),
    K(TK_K_ISO_LEVEL5_SHIFT, "iso_level5_shift", 57454, LK_NONE, 0),
};

uint32_t tk_key_from_pua(uint32_t code)
{
    uint32_t i;
    for (i = 0; i < TK_KEY_COUNT; i++)
        if (tk_kdefs[i].pua == code && code)
            return TK_KEY_BASE + i;
    return 0;
}

uint32_t tk_key_from_tilde(int n)
{
    switch (n) {
    case 1:
    case 7:
        return TK_K_HOME;
    case 2:
        return TK_K_INSERT;
    case 3:
        return TK_K_DELETE;
    case 4:
    case 8:
        return TK_K_END;
    case 5:
        return TK_K_PAGE_UP;
    case 6:
        return TK_K_PAGE_DOWN;
    case 25:
        return TK_K_F13;
    case 26:
        return TK_K_F14;
    case 28:
        return TK_K_F15;
    case 29:
        return TK_K_MENU;
    case 31:
    case 32:
    case 33:
    case 34:
        return TK_K_F17 + (uint32_t)(n - 31);
    default:
        break;
    }
    if (n >= 11 && n <= 15)
        return TK_K_F1 + (uint32_t)(n - 11);
    if (n >= 17 && n <= 21)
        return TK_K_F6 + (uint32_t)(n - 17);
    if (n == 23 || n == 24)
        return TK_K_F11 + (uint32_t)(n - 23);
    return 0;
}

uint32_t tk_key_from_letter(uint8_t f)
{
    switch (f) {
    case 'A':
        return TK_K_UP;
    case 'B':
        return TK_K_DOWN;
    case 'C':
        return TK_K_RIGHT;
    case 'D':
        return TK_K_LEFT;
    case 'E':
        return TK_K_KP_BEGIN;
    case 'F':
        return TK_K_END;
    case 'H':
        return TK_K_HOME;
    case 'P':
        return TK_K_F1;
    case 'Q':
        return TK_K_F2;
    case 'R':
        return TK_K_F3;
    case 'S':
        return TK_K_F4;
    default:
        return 0;
    }
}

uint32_t tk_key_from_ss3(uint8_t f)
{
    switch (f) {
    case 'M':
        return TK_K_KP_ENTER;
    case 'X':
        return TK_K_KP_EQUAL;
    case 'j':
        return TK_K_KP_MULTIPLY;
    case 'k':
        return TK_K_KP_ADD;
    case 'l':
        return TK_K_KP_SEPARATOR;
    case 'm':
        return TK_K_KP_SUBTRACT;
    case 'n':
        return TK_K_KP_DECIMAL;
    case 'o':
        return TK_K_KP_DIVIDE;
    default:
        break;
    }
    if (f >= 'p' && f <= 'y')
        return TK_K_KP_0 + (uint32_t)(f - 'p');
    return tk_key_from_letter(f);
}

const char* tk_key_name(uint32_t key, char* buf)
{
    switch (key) {
    case TK_KEY_ESCAPE:
        return "escape";
    case TK_KEY_ENTER:
        return "enter";
    case TK_KEY_TAB:
        return "tab";
    case TK_KEY_BACKSPACE:
        return "backspace";
    default:
        break;
    }
    if (key >= TK_KEY_BASE)
        return key < TK_K_COUNT_END ? tk_kdefs[key - TK_KEY_BASE].name : NULL;
    if (key < 0x20 || !tk_valid_scalar(key) || (key >= 0x7f && key <= 0x9f))
        return NULL;
    buf[tk_u8_put((uint8_t*)buf, key)] = 0;
    return buf;
}

uint32_t tk_key_from_name(const char* name, size_t n)
{
    uint32_t i;
    tk_u8_t u;
    uint32_t out[2], cp = 0;
    uint8_t enc[4];
    size_t k;
    int got = 0;
    if (!name || !n)
        return 0;
    if (n == 6 && !memcmp(name, "escape", 6))
        return TK_KEY_ESCAPE;
    if (n == 5 && !memcmp(name, "enter", 5))
        return TK_KEY_ENTER;
    if (n == 3 && !memcmp(name, "tab", 3))
        return TK_KEY_TAB;
    if (n == 9 && !memcmp(name, "backspace", 9))
        return TK_KEY_BACKSPACE;
    for (i = 0; i < TK_KEY_COUNT; i++)
        if (strlen(tk_kdefs[i].name) == n && !memcmp(tk_kdefs[i].name, name, n))
            return TK_KEY_BASE + i;
    if (n > 4)
        return 0;
    memset(&u, 0, sizeof u);
    for (k = 0; k < n; k++) {
        int m = tk_u8_step(&u, (uint8_t)name[k], out);
        if (m > 1 || (m == 1 && got))
            return 0;
        if (m == 1) {
            cp = out[0];
            got = 1;
        }
    }
    if (u.need || !got || cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || !tk_valid_scalar(cp))
        return 0;
    if (tk_u8_put(enc, cp) != n || memcmp(enc, name, n))
        return 0;
    return cp;
}
