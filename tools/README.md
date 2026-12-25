# tools/

Stato: **IMPLEMENTATO + TESTATO** (usati da `make`/`make test`).

- `mkimage.c` — tool host: formatta TushiFS e popola le immagini disco.
- `embed.py` — incorpora un binario come header C (testprog nel kernel).
- `update_pkg.py` — crea pacchetti update TUPD firmati HMAC (fixture test).
