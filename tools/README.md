# tools/

Stato: **IMPLEMENTATO + TESTATO** (usati da `make`/`make test`).

- `mkimage.c` — tool host: formatta TushiFS e popola le immagini disco.
- `embed.py` — incorpora un binario come header C (testprog nel kernel).
- `update_pkg.py` — crea pacchetti update TUPD firmati HMAC (fixture test).
- `fuzz.sh [scale]` — fuzz deterministico ASan/UBSan dei parser ELF64/PE32+/TushiFS/path_resolve (620k input a scala 1, come in CI).
