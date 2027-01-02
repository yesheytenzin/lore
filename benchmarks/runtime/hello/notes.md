# hello

Fixed deterministic output `hello\n` with no arguments. This is the startup
latency and baseline binary-size workload. Lore builds are freestanding
(`lang build -O3` for runtime, `lang build --min-size` for size); C uses
libc stdio, Rust uses `print!`, Go uses `fmt.Print`, and Zig writes through
`std.os.linux.write` from a `std.process.Init.Minimal` entry point (Zig
0.17's full `std.process.Init` pulls in the threaded I/O runtime, which is
not needed for one write). No language-specific algorithmic deviations.
