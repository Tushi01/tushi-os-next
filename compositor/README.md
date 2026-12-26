# compositor/

Stato: **IMPLEMENTATO + TESTATO** (M7). Il codice non vive in questa
directory: compositor/window manager ring 3 in `apps/desktop.c`,
primitive kernel display/input/shm in `kernel/display.c`, protocollo
finestre in `common/include/tushi/gui.h`, client in `sdk/gui_client.c`.
Dettagli: `docs/DESKTOP.md`.

Wayland subset (track F): il server protocollo puro vive qui
(`wayland.h` + `wayland_server.c`, host-testato), ospitato dal
desktop; design/limiti/prove in `docs/WAYLAND.md`.
