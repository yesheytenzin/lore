const std = @import("std");

fn writeAll(bytes: []const u8) !void {
  var off: usize = 0;
  while (off < bytes.len) {
    const n = std.os.linux.write(std.os.linux.STDOUT_FILENO, bytes.ptr + off, bytes.len - off);
    if (n == 0) return error.WriteFailed;
    off += n;
  }
}

const pieces = [4][]const u8{"alpha", "beta", "gamma", "delta"};

pub fn main(init: std.process.Init.Minimal) !void {
  var it = init.args.iterate();
  _ = it.next();
  const a_s = it.next() orelse return error.MissingArg;
  const n_s = it.next() orelse return error.MissingArg;
  const a = try std.fmt.parseInt(u64, a_s, 10);
  const n = try std.fmt.parseInt(u64, n_s, 10);
  const allocator = std.heap.smp_allocator;
  var used: u64 = 0;
  var s: []const u8 = "";
  var owned = false;
  var x = a;
  var i: u64 = 0;
  while (i < n) : (i += 1) {
    x = (x * 1103515245 + 12345) % 2147483647;
    const piece = pieces[@intCast(x % 4)];
    const new_len = s.len + piece.len;
    const next = try allocator.alloc(u8, new_len);
    used += new_len;
    @memcpy(next[0..s.len], s);
    @memcpy(next[s.len..], piece);
    if (owned) allocator.free(@constCast(s));
    s = next;
    owned = true;
  }
  var h: u64 = 2166136261;
  for (s) |ch| {
    h = ((h ^ @as(u64, ch)) * 16777619) & 4294967295;
  }
  var out_buf: [64]u8 = undefined;
  const out = try std.fmt.bufPrint(&out_buf, "{d} {d}\n", .{ s.len, h });
  try writeAll(out);
  var alloc_buf: [64]u8 = undefined;
  const alloc_out = try std.fmt.bufPrint(&alloc_buf, "alloc_bytes={d}\n", .{used});
  try writeAll(alloc_out);
  if (owned) allocator.free(@constCast(s));
}
