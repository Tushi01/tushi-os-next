/* Host unit tests for the pure parts of drivers/uhci.h: TD token
 * encoding, TD status decoding, HID usage translation, boot
 * keyboard report diffing, modifier mapping and mouse clamping.
 * The hardware path (drivers/uhci.c) is kernel-only and is only
 * exercised by booting QEMU with piix3-usb-uhci + usb-kbd/usb-mouse.
 *
 * Standalone main: gcc -std=c11 -Wall -Wextra -Werror
 *   -fsanitize=address,undefined -Icommon/include -Idrivers
 *   tests/host/test_uhci.c -o /tmp/test_uhci && /tmp/test_uhci */
#include <stdio.h>
#include <string.h>
#include "uhci.h"

static int passed, failed;
#define CHECK(name, cond) do { \
    if (cond) { passed++; printf("PASS %s\n", name); } \
    else { failed++; printf("FAIL %s (line %d)\n", name, __LINE__); } \
} while (0)

static void test_td_token(void)
{
    /* SETUP, addr 0, ep 0, DATA0, 8 bytes: maxlen field = 7. */
    CHECK("token setup addr0",
          uhci_td_token(UHCI_PID_SETUP, 0, 0, 0, 8)
          == (UHCI_PID_SETUP | (7u << 21)));
    /* IN, addr 1, ep 1, DATA1, 8 bytes. */
    CHECK("token in addr1 ep1 toggle",
          uhci_td_token(UHCI_PID_IN, 1, 1, 1, 8)
          == (UHCI_PID_IN | (1u << 8) | (1u << 15) | (1u << 19)
              | (7u << 21)));
    /* Zero length encodes as the 0x7FF null packet. */
    CHECK("token zero len null",
          uhci_td_token(UHCI_PID_OUT, 2, 0, 1, 0)
          == (UHCI_PID_OUT | (2u << 8) | (1u << 19) | (0x7FFu << 21)));
    /* Fields are masked to their widths. */
    CHECK("token fields masked",
          uhci_td_token(0x1FF, 0xFF, 0x1F, 3, 1)
          == (0xFFu | (0x7Fu << 8) | (0xFu << 15) | (1u << 19)));
    CHECK("token len1 maxlen0",
          (uhci_td_token(UHCI_PID_IN, 0, 0, 0, 1) >> 21) == 0);
}

static void test_td_status(void)
{
    CHECK("actlen none", uhci_td_actlen(0x7FFu) == 0);
    CHECK("actlen 1", uhci_td_actlen(0u) == 1);
    CHECK("actlen 8", uhci_td_actlen(7u) == 8);
    CHECK("actlen ignores status bits",
          uhci_td_actlen(7u | UHCI_TD_ACTIVE | UHCI_TD_NAK) == 8);
    CHECK("active not failed",
          !uhci_td_failed(UHCI_TD_ACTIVE | UHCI_TD_STALLED));
    CHECK("nak not failed", !uhci_td_failed(UHCI_TD_NAK));
    CHECK("stalled failed", uhci_td_failed(UHCI_TD_STALLED));
    CHECK("crc failed", uhci_td_failed(UHCI_TD_CRC_TIMEOUT));
    CHECK("clean completion not failed", !uhci_td_failed(7u));
}

static void test_usage_to_key(void)
{
    CHECK("usage a", uhci_hid_usage_to_key(0x04, 0, 0) == 'a');
    CHECK("usage z shift", uhci_hid_usage_to_key(0x1D, 1, 0) == 'Z');
    CHECK("usage a caps", uhci_hid_usage_to_key(0x04, 0, 1) == 'A');
    CHECK("usage a shift+caps", uhci_hid_usage_to_key(0x04, 1, 1) == 'a');
    CHECK("usage 1", uhci_hid_usage_to_key(0x1E, 0, 0) == '1');
    CHECK("usage 1 shift", uhci_hid_usage_to_key(0x1E, 1, 0) == '!');
    CHECK("usage 0 shift", uhci_hid_usage_to_key(0x27, 1, 0) == ')');
    CHECK("usage enter", uhci_hid_usage_to_key(0x28, 0, 0)
          == TUSHI_KEY_ENTER);
    CHECK("usage esc", uhci_hid_usage_to_key(0x29, 0, 0) == TUSHI_KEY_ESC);
    CHECK("usage backspace", uhci_hid_usage_to_key(0x2A, 0, 0)
          == TUSHI_KEY_BACKSPACE);
    CHECK("usage tab", uhci_hid_usage_to_key(0x2B, 0, 0) == TUSHI_KEY_TAB);
    CHECK("usage space", uhci_hid_usage_to_key(0x2C, 1, 1) == ' ');
    CHECK("usage minus shift", uhci_hid_usage_to_key(0x2D, 1, 0) == '_');
    CHECK("usage slash", uhci_hid_usage_to_key(0x38, 0, 0) == '/');
    CHECK("usage caps unmapped", uhci_hid_usage_to_key(0x39, 0, 0) == 0);
    CHECK("usage f1", uhci_hid_usage_to_key(0x3A, 0, 0) == TUSHI_KEY_F1);
    CHECK("usage f12", uhci_hid_usage_to_key(0x45, 0, 0)
          == TUSHI_KEY_F1 + 11);
    CHECK("usage home", uhci_hid_usage_to_key(0x4A, 0, 0) == TUSHI_KEY_HOME);
    CHECK("usage delete", uhci_hid_usage_to_key(0x4C, 0, 0)
          == TUSHI_KEY_DELETE);
    CHECK("usage right", uhci_hid_usage_to_key(0x4F, 0, 0)
          == TUSHI_KEY_RIGHT);
    CHECK("usage up", uhci_hid_usage_to_key(0x52, 0, 0) == TUSHI_KEY_UP);
    CHECK("usage keypad 7", uhci_hid_usage_to_key(0x5F, 0, 0) == '7');
    CHECK("usage keypad enter", uhci_hid_usage_to_key(0x58, 0, 0)
          == TUSHI_KEY_ENTER);
    CHECK("usage modifier unmapped",
          uhci_hid_usage_to_key(0xE1, 0, 0) == 0);
    CHECK("usage zero unmapped", uhci_hid_usage_to_key(0, 0, 0) == 0);
    CHECK("usage unknown unmapped",
          uhci_hid_usage_to_key(0xFF, 0, 0) == 0);
}

static void test_mods(void)
{
    CHECK("mods none", uhci_hid_mods(0) == 0);
    CHECK("mods lctrl", uhci_hid_mods(0x01) == TUSHI_MOD_CTRL);
    CHECK("mods rshift", uhci_hid_mods(0x20) == TUSHI_MOD_SHIFT);
    CHECK("mods lalt+rctrl",
          uhci_hid_mods(0x05) == (TUSHI_MOD_ALT | TUSHI_MOD_CTRL));
    CHECK("mods gui dropped", uhci_hid_mods(0x88) == 0);
}

static void test_kbd_diff(void)
{
    uhci_kbd_diff_t d;
    const uint8_t empty[8] = {0};
    const uint8_t a[8] = {0, 0, 0x04, 0, 0, 0, 0, 0};
    const uint8_t ab[8] = {0x02, 0, 0x04, 0x05, 0, 0, 0, 0};
    const uint8_t b[8] = {0, 0, 0x05, 0, 0, 0, 0, 0};
    const uint8_t roll[8] = {0, 0, 1, 1, 1, 1, 1, 1};
    const uint8_t dup[8] = {0, 0, 0x04, 0x04, 0, 0, 0, 0};

    CHECK("diff press a",
          uhci_kbd_diff(empty, a, &d) == 0 && d.n_down == 1
          && d.down[0] == 0x04 && d.n_up == 0);
    CHECK("diff hold a",
          uhci_kbd_diff(a, a, &d) == 0 && d.n_down == 0 && d.n_up == 0);
    CHECK("diff add b (modifier byte ignored)",
          uhci_kbd_diff(a, ab, &d) == 0 && d.n_down == 1
          && d.down[0] == 0x05 && d.n_up == 0);
    CHECK("diff release a keep b",
          uhci_kbd_diff(ab, b, &d) == 0 && d.n_down == 0
          && d.n_up == 1 && d.up[0] == 0x04);
    CHECK("diff release all",
          uhci_kbd_diff(ab, empty, &d) == 0 && d.n_up == 2);
    CHECK("diff rollover rejected", uhci_kbd_diff(a, roll, &d) == -1);
    CHECK("diff duplicate slot once",
          uhci_kbd_diff(empty, dup, &d) == 0 && d.n_down == 1);
    CHECK("diff null rejected", uhci_kbd_diff(NULL, a, &d) == -1
          && uhci_kbd_diff(a, NULL, &d) == -1
          && uhci_kbd_diff(a, a, NULL) == -1);
}

static void test_mouse_apply(void)
{
    int32_t x, y;
    uhci_mouse_apply(640, 400, 10, -5, &x, &y);
    CHECK("mouse move", x == 650 && y == 395);
    uhci_mouse_apply(0, 0, -10, -10, &x, &y);
    CHECK("mouse clamp low", x == 0 && y == 0);
    uhci_mouse_apply(1279, 799, 10, 10, &x, &y);
    CHECK("mouse clamp high", x == 1279 && y == 799);
    uhci_mouse_apply(100, 100, -128, 127, &x, &y);
    CHECK("mouse extreme deltas", x == 0 && y == 227);
}

int main(void)
{
    test_td_token();
    test_td_status();
    test_usage_to_key();
    test_mods();
    test_kbd_diff();
    test_mouse_apply();
    printf("test_uhci: %d PASS, %d FAIL\n", passed, failed);
    return failed ? 1 : 0;
}
