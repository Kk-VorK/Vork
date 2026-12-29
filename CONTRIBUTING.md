# Contributing to Vork

Thank you for your interest in Vork. This project is released under the
[MIT License](LICENSE). By submitting a contribution, you agree that your work
is licensed under the same terms.

## Development environment

Vork targets C++23 on POSIX systems (Linux and macOS), with Python 3.13 and
pybind11 bindings. The core build requires:

- CMake >= 3.25
- A C++23-capable compiler (GCC 14 is the reference compiler)
- Python 3.13 (interpreter and development headers)
- pybind11
- POSIX threads

Eigen3 >= 3.4 is optional and only required when the math analyzer and
visualizer support are enabled with `-DVORK_ENABLE_MATH=ON` (default `OFF`).
The default build has zero external C++ dependencies.

On Debian 13 (Trixie):

```bash
# Core (zero external C++ dependencies)
sudo apt-get install build-essential cmake ninja-build \
  python3 python3-dev pybind11-dev

# Optional math analyzer and visualizer support
sudo apt-get install libeigen3-dev
```

## Build and test

```bash
# Default core build (VORK_ENABLE_MATH=OFF)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DVORK_ENABLE_NATIVE_OPT=OFF \
  -DVORK_ENABLE_MATH=OFF
cmake --build build -j"$(nproc)" --target vorkd vork-cli vork-http vork-redis vork_tests
cmake --build build -j"$(nproc)" --target vork
ctest --test-dir build --output-on-failure
PYTHONPATH=build python3 -c "import vork"

# Optional math build (VORK_ENABLE_MATH=ON, requires Eigen3 >= 3.4)
cmake -S . -B build-math -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DVORK_ENABLE_NATIVE_OPT=OFF \
  -DVORK_ENABLE_MATH=ON
cmake --build build-math -j"$(nproc)" \
  --target vorkd vork-cli vork-http vork-redis vork_tests vork_math_headers_check
cmake --build build-math -j"$(nproc)" --target vork
ctest --test-dir build-math --output-on-failure
PYTHONPATH=build-math python3 -c "import vork"
```

Use `-DVORK_ENABLE_NATIVE_OPT=ON` only for local release builds tied to the
build machine's CPU. Leave it `OFF` for portable artifacts, containers and CI.
Use `-DVORK_ENABLE_VISUALIZERS=ON` to request Raylib visualizer support; CMake
automatically enables `VORK_ENABLE_MATH` in that mode.

The default test suite contains 13 CTest suites:

```text
vork_vor, vork_vordb, vork_wal, vork_vault, vork_config, vork_inspector,
vork_ipc, vork_routing, vork_overlay, vork_http, vork_security,
vork_platform, vork_migrate
```

With `VORK_ENABLE_MATH=ON`, a 14th suite (`vork_math_headers`) runs
`vork_math_headers_check` to verify every header under `include/vork/math/`.

Integration suites launch the built daemon and bridges from
`tests/test_process.hpp`; the Python migration suite receives the `vorkd` and
`vork-http` target paths from CMake. Keep tests self-contained in temporary
directories with free ports.

## Code style and conventions

- C++23, standard library and POSIX APIs; avoid adding runtime dependencies to
  the service binaries.
- Format with 4-space indentation and keep surrounding naming conventions.
- Comments, user-facing messages, documentation and tests are in English.
- Header-only library code lives under `include/vork/`; platform abstractions
  belong in `include/vork/core/platform.hpp`.
- Math headers under `include/vork/math/` use `namespace vork` or
  `namespace vork::math`, include other project headers as `<vork/...>`, and
  use English comments and identifiers. Keep Eigen3-dependent code in headers
  that are only compiled when `VORK_ENABLE_MATH=ON`.
- New C++ tests use `VORK_TEST("suite/name")` from `tests/runner.hpp` and
  `CHECK`/`REQUIRE`. Match existing suites and keep the suite count stable
  unless a new `add_test` entry is explicitly needed.
- When iterating over a live `VorDB` from a reader loop, pause briefly between
  acquisitions so `std::shared_mutex` writers are not starved.
- Python source must remain standard-library only for the SDK and migration
  tools.

## Compatibility rules

On-disk and wire compatibility is a hard requirement:

- Do not change `VORDB001`, `VORDB002`, `VORDB003`, `VORWAL01`, `VORCFG01`,
  `KIPC`, `KIPC0001`, `KIPC0002`, `PONG_KLIBD_V2`, `HEADER_SIZE = 16`,
  protocol versions, route bit layouts, WAL/OpCode byte values or file
  extensions `.k`, `.w`, `.x`.
- Preserve the `klib.snapshot/v1` snapshot format.
- Keep `VORK_*` environment variables as the primary interface with `KLIB_*`
  fallbacks for older deployments.
- Keep the `k-*` BusyBox aliases and `k-cli` compatibility symlink pointing to
  `vork-cli`.
- Sealed `.x` files and plaintext token/ACL files must continue to fail closed
  on corruption.

## Pull request guidelines

1. Keep each change focused and explain the motivation and behavior change.
2. Add or update tests for bug fixes, compatibility shims and new features.
3. Run the full build and all 13 CTest suites locally before opening the PR;
   when changing `include/vork/math/` or CMake options, run both
   `VORK_ENABLE_MATH=OFF` and `VORK_ENABLE_MATH=ON` (14 suites) and build the
   `vork` Python module last in each configuration.
4. Confirm no new compiler warnings are introduced.
5. Update `README.md`, `ROADMAP.md`, `AGENTS.md` and deployment manifests when
   commands, paths, environment variables or versions change.
6. Never commit generated vaults (`*.k`), WAL files (`*.w`), secrets or sealed
   `*.x` configuration artifacts.
7. For security issues, follow [SECURITY.md](SECURITY.md) instead of opening a
   public issue.
