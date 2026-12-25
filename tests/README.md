# tests/

- `host/` — unit test host ASan/UBSan su logica pura (ELF/PE, PMM/VMM/
  heap, TushiFS/FAT32/GPT, PCI, ACPI, net, gfx, driver decode).
- `boot_test.py` — boot test QEMU/OVMF M1-M8: marker seriali,
  screendump, negativi, fault indotti, persistenza, shell, GUI.
- `boot_m9m10.py` — dentro `make test-boot`: AHCI/UHCI/AC97/virtio-net,
  GPT, installer, update A/B/rollback/recovery.
- `compat/` — app di prova Linux (ELF statico) e Windows (PE32+).

Vedi `TESTING.md` per conteggi e limiti NOT TESTED.
