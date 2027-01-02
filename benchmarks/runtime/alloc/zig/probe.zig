const std = @import("std");

fn writeAll(bytes: []const u8) !void {
  var off: usize = 0;
  while (off < bytes.len) {
    const n = std.os.linux.write(std.os.linux.STDOUT_FILENO, bytes.ptr + off, bytes.len - off);
    if (n == 0) return error.WriteFailed;
    off += n;
  }
}

var sink: ?*u64 = null;

pub fn main(init: std.process.Init.Minimal) !void {
  var it = init.args.iterate();
  _ = it.next();
  const a_s = it.next() orelse return error.MissingArg;
  const n_s = it.next() orelse return error.MissingArg;
  const a = try std.fmt.parseInt(u64, a_s, 10);
  const n = try std.fmt.parseInt(u64, n_s, 10);
  const allocator = std.heap.smp_allocator;
  var used: u64 = 0;
  var acc: u64 = 0;
  var i: u64 = 0;
  while (i < n) : (i += 1) {
    const q = try allocator.create(u64);
    used += @sizeOf(u64);
    q.* = i + a;
    @as(*volatile ?*u64, &sink).* = q;
    acc ^= q.*;
    allocator.destroy(q);
  }
  var acc_buf: [32]u8 = undefined;
  const acc_out = try std.fmt.bufPrint(&acc_buf, "{d}\n", .{acc ^ a});
  try writeAll(acc_out);
  var buf: [64]u8 = undefined;
  const out = try std.fmt.bufPrint(&buf, "alloc_bytes={d}\n", .{used});
  try writeAll(out);
}
