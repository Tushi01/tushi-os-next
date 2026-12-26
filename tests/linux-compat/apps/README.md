# Big third-party musl apps (swarm track E)

Real upstream applications, built musl-static from pinned
official sources and run in the M6 self-test on every boot:

| App | Version | License | Source |
|---|---|---|---|
| Lua interpreter (`/bin/lua`) | 5.4.8 | MIT | lua.org tarball, sha256 pinned |
| SQLite CLI (`/bin/sqlite3`) | 3.50.4 | public domain | sqlite.org amalgamation zip, sha256 + sqlite3.c sha3-256 pinned |
| SQLite amalgamation test (`/bin/sqlite-test`) | 3.50.4 | public domain + our harness | same amalgamation |

- `fetch.sh <dest>` downloads (or reuses a checksum-verified
  cache), verifies, extracts. Sources land in
  `build/apps-src/` (gitignored); nothing third-party is
  committed. A blocked download fails the build loudly.
  Declared fallback if the network is unavailable:
  `apt-get source lua5.4 sqlite3` with re-pinning (not
  automatic, versions would differ).
- Build: `make apps` (Makefile section "Swarm track E"),
  `musl-gcc -O2 -s -static`; Lua with `-DLUA_USE_POSIX`
  (no readline, no dlopen/`package.loadlib`), SQLite with
  `SQLITE_THREADSAFE=1`, `SQLITE_OMIT_LOAD_EXTENSION`, CLI
  also `SQLITE_ENABLE_MATH_FUNCTIONS`.
- Run: kernel M6 self-test spawns `/bin/lua
  /usr/share/lua/selftest.lua` (exit 51, `LUA-APP-OK`),
  `/bin/sqlite3 --version` (exit 0), `/bin/sqlite-test`
  (exit 52, `SQLITE-APP-OK`; database at
  `$HOME/sqlite-selftest.db` on TushiFS, `SQLITE-PERSIST-OK`
  when a previous boot of the same disk left it there).
- Guided kernel fix: SQLite's unix VFS needs fcntl
  F_GETLK/F_SETLK/F_SETLKW byte-range locks (was ENOSYS);
  implemented in `kernel/syscall.c` with declared
  simplifications (see comment there and
  `docs/LINUX_SYSCALL_STATUS.md`).
- Results/limitations: `docs/LINUX_APPLICATION_MATRIX.md`;
  licenses: `docs/THIRD-PARTY.md`.
- Python: NOT attempted (stretch only if Lua+SQLite closed
  early; they needed the fcntl lock work, so no).
