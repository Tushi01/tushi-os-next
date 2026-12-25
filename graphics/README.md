# graphics

Stato: **IMPLEMENTATO + TESTATO** (M7).

Stack grafico nativo software: `sdk/gfx.c` (primitive pure
host-testate), `sdk/gui_client.c` (protocollo finestre su shm+IPC),
display/input kernel in `kernel/display.c` + `drivers/ps2.c`.
GPU acceleration PIANIFICATO. Dettagli docs/DESKTOP.md.
