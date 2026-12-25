/* PS/2 scancode set 1 translation (pure, host-testable, M7).
 * Maps make codes to TUSHI_KEY codes / ASCII, honouring shift and caps.
 * Extended (0xE0-prefixed) codes are passed with ext=1. */
#ifndef TUSHI_DRIVERS_PS2_KEYS_H
#define TUSHI_DRIVERS_PS2_KEYS_H

#include <stdint.h>
#include "tushi/syscall.h"

/* Returns the key code, or 0 for modifiers/unknown. Modifier state
 * is tracked by the caller (shift/ctrl/alt/caps make+break). */
static inline int32_t ps2_scancode_to_key(uint8_t code, int ext,
                                          int shift, int caps)
{
    if (ext) {
        switch (code) {
        case 0x48: return TUSHI_KEY_UP;
        case 0x50: return TUSHI_KEY_DOWN;
        case 0x4B: return TUSHI_KEY_LEFT;
        case 0x4D: return TUSHI_KEY_RIGHT;
        case 0x47: return TUSHI_KEY_HOME;
        case 0x4F: return TUSHI_KEY_END;
        case 0x53: return TUSHI_KEY_DELETE;
        case 0x1C: return TUSHI_KEY_ENTER; /* keypad enter */
        default: return 0;
        }
    }
    /* Letters: rows of set-1 make codes. */
    static const char row_q[] = "qwertyuiop";
    static const char row_a[] = "asdfghjkl";
    static const char row_z[] = "zxcvbnm";
    int upper = shift ^ caps;
    if (code >= 0x10 && code <= 0x19) {
        char c = row_q[code - 0x10];
        return upper ? c - 'a' + 'A' : c;
    }
    if (code >= 0x1E && code <= 0x26) {
        char c = row_a[code - 0x1E];
        return upper ? c - 'a' + 'A' : c;
    }
    if (code >= 0x2C && code <= 0x32) {
        char c = row_z[code - 0x2C];
        return upper ? c - 'a' + 'A' : c;
    }
    if (code >= 0x3B && code <= 0x44) /* F1..F10 */
        return TUSHI_KEY_F1 + (code - 0x3B);
    if (code == 0x57) return TUSHI_KEY_F1 + 10; /* F11 */
    if (code == 0x58) return TUSHI_KEY_F1 + 11; /* F12 */
    switch (code) {
    case 0x01: return TUSHI_KEY_ESC;
    case 0x02: return shift ? '!' : '1';
    case 0x03: return shift ? '@' : '2';
    case 0x04: return shift ? '#' : '3';
    case 0x05: return shift ? '$' : '4';
    case 0x06: return shift ? '%' : '5';
    case 0x07: return shift ? '^' : '6';
    case 0x08: return shift ? '&' : '7';
    case 0x09: return shift ? '*' : '8';
    case 0x0A: return shift ? '(' : '9';
    case 0x0B: return shift ? ')' : '0';
    case 0x0C: return shift ? '_' : '-';
    case 0x0D: return shift ? '+' : '=';
    case 0x0E: return TUSHI_KEY_BACKSPACE;
    case 0x0F: return TUSHI_KEY_TAB;
    case 0x1A: return shift ? '{' : '[';
    case 0x1B: return shift ? '}' : ']';
    case 0x1C: return TUSHI_KEY_ENTER;
    case 0x27: return shift ? ':' : ';';
    case 0x28: return shift ? '"' : '\'';
    case 0x29: return shift ? '~' : '`';
    case 0x2B: return shift ? '|' : '\\';
    case 0x33: return shift ? '<' : ',';
    case 0x34: return shift ? '>' : '.';
    case 0x35: return shift ? '?' : '/';
    case 0x39: return ' ';
    /* Numeric keypad (numlock assumed on) */
    case 0x37: return '*';
    case 0x47: return '7';
    case 0x48: return '8';
    case 0x49: return '9';
    case 0x4A: return '-';
    case 0x4B: return '4';
    case 0x4C: return '5';
    case 0x4D: return '6';
    case 0x4E: return '+';
    case 0x4F: return '1';
    case 0x50: return '2';
    case 0x51: return '3';
    case 0x52: return '0';
    case 0x53: return '.';
    default: return 0;
    }
}

/* Modifier make codes (set 1). Returns TUSHI_MOD_* bit or 0;
 * caps lock is 0x3A and toggles on make. */
static inline uint32_t ps2_scancode_modifier(uint8_t code, int ext)
{
    if (code == 0x2A || code == 0x36) return TUSHI_MOD_SHIFT;
    if (code == 0x1D) return TUSHI_MOD_CTRL; /* also E0 1D right ctrl */
    if (code == 0x38) return TUSHI_MOD_ALT;  /* also E0 38 right alt */
    (void)ext;
    return 0;
}

#endif /* TUSHI_DRIVERS_PS2_KEYS_H */
