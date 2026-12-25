/* libtushilinux.so.1: our shared library for the dynamic-ELF
 * proof. Exported function + data so the app exercises
 * JUMP_SLOT and GLOB_DAT relocations through ld-tushi. */
int tushi_counter = 100;

int tushi_add(int a, int b) { return a + b; }

int tushi_bump(void) { return ++tushi_counter; }

const char *tushi_msg(void) { return "libtushilinux"; }
