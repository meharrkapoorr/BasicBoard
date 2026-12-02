# performance

The measurements are for the Basic Board process on a Debian 13.7 x86-64
cloud VM running Linux 6.18.64. Its Intel Xeon Platinum 8573C exposed three
logical CPUs, with a cgroup quota of two CPU cores and an 8 GiB memory limit.
The release build used GCC 14.2.0 with CMake's Release optimizations,
SQLite 3.46.1, libcurl 8.14.1 and OpenSSL 3.5.7.

- Startup with a terminal capability reply was 24.3 ms median over 20
  launches. The minimum was 22.2 ms, the 95th percentile was 28.0 ms, and
  the slowest launch was 28.3 ms. A launch without a reply took 520.5 ms.
- Idle resident memory stayed at 8,608 KiB (8.41 MiB) across eight samples.
- Idle CPU time was 0.01 seconds over 35.07 seconds, or 0.03% of one CPU.
- The unstripped executable was 1,504,864 bytes (1.44 MiB).

Every timed launch with a capability reply finished within 200 ms.
FTXUI waits up to 500 ms for terminals that ignore its capability query.

The release loop on POSIX waits for input and uses a pipe to wake for
clock, system and service updates. The system panel samples every 30
seconds by default. Windows uses FTXUI's console loop.

## reproduce

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/board_terminal_tests --benchmark "$PWD/build/basicboard"
```

The Linux benchmark uses a 100×30 pseudoterminal. Startup runs from before
`forkpty` to receipt of the first dashboard frame. Each of 20 processes
starts with a fresh temporary data directory and creates its SQLite
database. One warm-up launch is discarded. Filesystem caches are left in
their normal state. The harness answers FTXUI's standard VT capability
query and also records a separate launch with no answer.

The idle run uses the default configuration, including system sampling and
the clock. After three seconds of settling, it samples `VmRSS` from
`/proc/PID/status` every five seconds and measures user plus system CPU
ticks from `/proc/PID/stat` over 35 seconds. RSS includes loaded libraries
and SQLite. The test launches no browser and measures no child processes.
The executable size is the unstripped file size.

## checks

The core suite covers command parsing, configuration, time grid positioning,
overlap lanes, persistence and rollback, iCalendar interchange, notes, and
parsing sample HTTP responses. The pseudoterminal suite exercises the built
program with keystrokes, an external editor and browser handoff, persistence
after restart, and terminal resizing. Its fixture uses an isolated data
directory and local test helpers. On Linux it also checks Instagram browser
handoff, notification filtering, hidden previews, and phone disconnects.

Both suites passed on Linux in the clean Release build and in an AddressSanitizer
and UndefinedBehaviorSanitizer build with leak detection enabled.

```sh
ctest --test-dir build --output-on-failure
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DBASICBOARD_SANITIZE=ON
cmake --build build-asan
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
  ctest --test-dir build-asan --output-on-failure
```
