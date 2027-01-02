const std = @import("std");

fn writeAll(bytes: []const u8) !void {
  var off: usize = 0;
  while (off < bytes.len) {
    const n = std.os.linux.write(std.os.linux.STDOUT_FILENO, bytes.ptr + off, bytes.len - off);
    if (n == 0) return error.WriteFailed;
    off += n;
  }
}

pub fn main(_: std.process.Init.Minimal) !void {
  try writeAll("hello\n");
}
