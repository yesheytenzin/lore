# Package manager fixtures

Owned by the package manager wave (`src/pkg/**`, `tests/unit/test_pkg.c`).

- `fixtures/basic/`: root package with a shared path-dependency DAG
  (`root -> {mid, util}`, `mid -> util`).
- `fixtures/cycle/`: two packages depending on each other (cycle detection).
- `fixtures/forbidden/`: manifest with a forbidden `scripts` key (E0345).

Run the unit test from the repository root:

```sh
cc -std=c11 -Isrc -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE=1 \
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wcast-qual \
  -Wstrict-prototypes -Wmissing-prototypes -Wvla -Wformat=2 -fno-common \
  -Werror=implicit-function-declaration -Werror \
  tests/unit/test_pkg.c src/pkg/*.c src/store/sha256.c -o /tmp/pkg_test
/tmp/pkg_test
```

This wave supports path dependencies only. Git/registry sources, network
fetch, and `add`/`remove`/`update` are deferred and fail with explicit
errors. Lockfile, vendor manifest, and JSON outputs are deterministic
(`schema_version: 1`). Forbidden manifest keys `build`/`scripts`/`hooks` are
rejected with an `E0345:` diagnostic, registered as `forbidden_package_key` in
`spec/diagnostics.md` and covered by `tests/unit/test_pkg.c`.
