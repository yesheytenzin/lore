const std = @import("std");

fn writeAll(bytes: []const u8) !void {
  var off: usize = 0;
  while (off < bytes.len) {
    const n = std.os.linux.write(std.os.linux.STDOUT_FILENO, bytes.ptr + off, bytes.len - off);
    if (n == 0) return error.WriteFailed;
    off += n;
  }
}

pub fn main(init: std.process.Init.Minimal) !void {
  var it = init.args.iterate();
  _ = it.next();
  const a_s = it.next() orelse return error.MissingArg;
  const n_s = it.next() orelse return error.MissingArg;
  const a = try std.fmt.parseInt(u64, a_s, 10);
  const n = try std.fmt.parseInt(u64, n_s, 10);
  var x = a;
  var h: u64 = 2166136261;
  var i: u64 = 0;
  while (i < n) : (i += 1) {
    x = (x * 1103515245 + 12345) % 2147483647;
    const b = x & 255;
    h = ((h ^ b) * 16777619) & 4294967295;
  }
  var buf: [32]u8 = undefined;
  const out = try std.fmt.bufPrint(&buf, "{d}\n", .{h});
  try writeAll(out);
}
