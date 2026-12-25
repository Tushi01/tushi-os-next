# scripts/

- `make-esp.sh` — crea l'immagine ESP FAT (MBR, sviluppo/test).
- `make-gpt.py` — crea l'immagine GPT con ESP FAT32 (M10).
- `run-qemu.sh` — avvia l'ESP in QEMU con OVMF (seriale su stdio).
- `push-github-api.py` — replay di commit locali su GitHub via git-data
  API (base locale/remota esplicita, auth via surrogate, niente token).
