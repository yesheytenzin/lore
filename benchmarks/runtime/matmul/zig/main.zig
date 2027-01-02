const std = @import("std");

fn writeAll(bytes: []const u8) !void {
  var off: usize = 0;
  while (off < bytes.len) {
    const n = std.os.linux.write(std.os.linux.STDOUT_FILENO, bytes.ptr + off, bytes.len - off);
    if (n == 0) return error.WriteFailed;
    off += n;
  }
}

const N: usize = 20;

pub fn main(init: std.process.Init.Minimal) !void {
  var it = init.args.iterate();
  _ = it.next();
  const seed_s = it.next() orelse return error.MissingArg;
  const rounds_s = it.next() orelse return error.MissingArg;
  const seed = try std.fmt.parseInt(u64, seed_s, 10);
  const rounds = try std.fmt.parseInt(u64, rounds_s, 10);
  var a: [N * N]f64 = undefined;
  var b: [N * N]f64 = undefined;
  var c: [N * N]f64 = undefined;
  var acc: i64 = 0;
  var r: u64 = 0;
  while (r < rounds) : (r += 1) {
    for (0..N) |i| {
      for (0..N) |j| {
        const av = ((@as(u64, @intCast(i)) * 31 + @as(u64, @intCast(j)) * 17 + r * 13 + seed) % 89);
        const bv = ((@as(u64, @intCast(i)) * 19 + @as(u64, @intCast(j)) * 29 + r * 7 + seed * 3) % 83);
        a[i * N + j] = @floatFromInt(av);
        b[i * N + j] = @floatFromInt(bv);
      }
    }
    for (0..N) |i| {
      for (0..N) |j| {
        var s: f64 = 0.0;
        for (0..N) |k| {
          s += a[i * N + k] * b[k * N + j];
        }
        c[i * N + j] = s;
      }
    }
    for (0..N) |i| {
      for (0..N) |j| {
        acc = @mod(acc + @as(i64, @intFromFloat(c[i * N + j])), 1000000007);
      }
    }
  }
  var buf: [32]u8 = undefined;
  const out = try std.fmt.bufPrint(&buf, "{d}\n", .{acc});
  try writeAll(out);
}
