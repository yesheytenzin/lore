const std = @import("std");

fn writeAll(bytes: []const u8) !void {
  var off: usize = 0;
  while (off < bytes.len) {
    const n = std.os.linux.write(std.os.linux.STDOUT_FILENO, bytes.ptr + off, bytes.len - off);
    if (n == 0) return error.WriteFailed;
    off += n;
  }
}

const N: usize = 256;

fn sift(a: []u64, start: i32, end: i32) void {
  var root = start;
  while (true) {
    const child = root * 2 + 1;
    if (child > end) return;
    var swap_i = root;
    if (a[@intCast(swap_i)] < a[@intCast(child)]) swap_i = child;
    if (child + 1 <= end and a[@intCast(swap_i)] < a[@intCast(child + 1)]) swap_i = child + 1;
    if (swap_i == root) return;
    const t = a[@intCast(root)];
    a[@intCast(root)] = a[@intCast(swap_i)];
    a[@intCast(swap_i)] = t;
    root = swap_i;
  }
}

fn heapSort(a: []u64, n: i32) void {
  var start = @divTrunc(n, 2) - 1;
  while (start >= 0) {
    sift(a, start, n - 1);
    start -= 1;
  }
  var end = n - 1;
  while (end > 0) {
    const t = a[0];
    a[0] = a[@intCast(end)];
    a[@intCast(end)] = t;
    end -= 1;
    sift(a, 0, end);
  }
}

pub fn main(init: std.process.Init.Minimal) !void {
  var it = init.args.iterate();
  _ = it.next();
  const seed_s = it.next() orelse return error.MissingArg;
  const rounds_s = it.next() orelse return error.MissingArg;
  const seed = try std.fmt.parseInt(u64, seed_s, 10);
  const rounds = try std.fmt.parseInt(u64, rounds_s, 10);
  var a: [N]u64 = undefined;
  var acc: u64 = 0;
  var x = seed;
  var r: u64 = 0;
  while (r < rounds) : (r += 1) {
    var i: usize = 0;
    while (i < N) : (i += 1) {
      x = (x * 1103515245 + 12345) % 2147483647;
      a[i] = x % 100000;
    }
    heapSort(&a, N);
    var sum: u64 = 0;
    for (a) |v| sum += v;
    acc = (acc * 1000003 + sum) % 1000000007;
  }
  var buf: [32]u8 = undefined;
  const out = try std.fmt.bufPrint(&buf, "{d}\n", .{acc});
  try writeAll(out);
}
