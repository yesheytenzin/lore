const std = @import("std");

fn writeAll(bytes: []const u8) !void {
  var off: usize = 0;
  while (off < bytes.len) {
    const n = std.os.linux.write(std.os.linux.STDOUT_FILENO, bytes.ptr + off, bytes.len - off);
    if (n == 0) return error.WriteFailed;
    off += n;
  }
}

const Parser = struct {
  s: []const u8,
  i: usize,
  out: []u8,
  on: usize,

  fn skipWs(p: *Parser) void {
    while (p.i < p.s.len) {
      const c = p.s[p.i];
      if (c == ' ' or c == '\n' or c == '\r' or c == '\t') {
        p.i += 1;
      } else {
        break;
      }
    }
  }

  fn put(p: *Parser, c: u8) void {
    p.out[p.on] = c;
    p.on += 1;
  }

  fn matchLit(p: *Parser, lit: []const u8) bool {
    if (p.i + lit.len > p.s.len) return false;
    if (!std.mem.eql(u8, p.s[p.i..p.i + lit.len], lit)) return false;
    for (lit) |ch| p.put(ch);
    p.i += lit.len;
    return true;
  }

  fn isDigit(c: u8) bool {
    return c >= '0' and c <= '9';
  }

  fn parseString(p: *Parser) bool {
    if (p.i >= p.s.len or p.s[p.i] != '"') return false;
    p.put(p.s[p.i]);
    p.i += 1;
    while (p.i < p.s.len) {
      const c = p.s[p.i];
      p.i += 1;
      p.put(c);
      if (c == '\\') {
        if (p.i >= p.s.len) return false;
        p.put(p.s[p.i]);
        p.i += 1;
      } else if (c == '"') {
        return true;
      }
    }
    return false;
  }

  fn parseNumber(p: *Parser) bool {
    if (p.i < p.s.len and p.s[p.i] == '-') {
      p.put(p.s[p.i]);
      p.i += 1;
    }
    if (p.i >= p.s.len or !isDigit(p.s[p.i])) return false;
    p.put(p.s[p.i]);
    p.i += 1;
    while (p.i < p.s.len and isDigit(p.s[p.i])) {
      p.put(p.s[p.i]);
      p.i += 1;
    }
    if (p.i < p.s.len and p.s[p.i] == '.') {
      p.put(p.s[p.i]);
      p.i += 1;
      if (p.i >= p.s.len or !isDigit(p.s[p.i])) return false;
      while (p.i < p.s.len and isDigit(p.s[p.i])) {
        p.put(p.s[p.i]);
        p.i += 1;
      }
    }
    if (p.i < p.s.len and (p.s[p.i] == 'e' or p.s[p.i] == 'E')) {
      p.put(p.s[p.i]);
      p.i += 1;
      if (p.i < p.s.len and (p.s[p.i] == '+' or p.s[p.i] == '-')) {
        p.put(p.s[p.i]);
        p.i += 1;
      }
      if (p.i >= p.s.len or !isDigit(p.s[p.i])) return false;
      while (p.i < p.s.len and isDigit(p.s[p.i])) {
        p.put(p.s[p.i]);
        p.i += 1;
      }
    }
    return true;
  }

  fn parseValue(p: *Parser) bool {
    p.skipWs();
    if (p.i >= p.s.len) return false;
    const c = p.s[p.i];
    if (c == '"') return p.parseString();
    if (c == '{') return p.parseObject();
    if (c == '[') return p.parseArray();
    if (c == 't') return p.matchLit("true");
    if (c == 'f') return p.matchLit("false");
    if (c == 'n') return p.matchLit("null");
    if (c == '-' or isDigit(c)) return p.parseNumber();
    return false;
  }

  fn parseArray(p: *Parser) bool {
    p.put('[');
    p.i += 1;
    p.skipWs();
    if (p.i < p.s.len and p.s[p.i] == ']') {
      p.put(']');
      p.i += 1;
      return true;
    }
    while (true) {
      if (!p.parseValue()) return false;
      p.skipWs();
      if (p.i >= p.s.len) return false;
      if (p.s[p.i] == ',') {
        p.put(',');
        p.i += 1;
        continue;
      }
      if (p.s[p.i] == ']') {
        p.put(']');
        p.i += 1;
        return true;
      }
      return false;
    }
  }

  fn parseObject(p: *Parser) bool {
    p.put('{');
    p.i += 1;
    p.skipWs();
    if (p.i < p.s.len and p.s[p.i] == '}') {
      p.put('}');
      p.i += 1;
      return true;
    }
    while (true) {
      p.skipWs();
      if (!p.parseString()) return false;
      p.skipWs();
      if (p.i >= p.s.len or p.s[p.i] != ':') return false;
      p.put(':');
      p.i += 1;
      if (!p.parseValue()) return false;
      p.skipWs();
      if (p.i >= p.s.len) return false;
      if (p.s[p.i] == ',') {
        p.put(',');
        p.i += 1;
        continue;
      }
      if (p.s[p.i] == '}') {
        p.put('}');
        p.i += 1;
        return true;
      }
      return false;
    }
  }

  fn parseDoc(p: *Parser) bool {
    if (!p.parseValue()) return false;
    p.skipWs();
    return p.i == p.s.len;
  }
};

fn fnv1a32(data: []const u8) u64 {
  var h: u64 = 2166136261;
  for (data) |b| {
    h = ((h ^ @as(u64, b)) * 16777619) & 4294967295;
  }
  return h;
}

pub fn main(init: std.process.Init.Minimal) !void {
  var it = init.args.iterate();
  _ = it.next();
  const doc = it.next() orelse return error.MissingArg;
  const rounds_s = it.next() orelse return error.MissingArg;
  const rounds = try std.fmt.parseInt(u64, rounds_s, 10);
  const allocator = std.heap.smp_allocator;
  var total_len: u64 = 0;
  var total_hash: u64 = 0;
  var r: u64 = 0;
  while (r < rounds) : (r += 1) {
    const out = try allocator.alloc(u8, doc.len + 1);
    defer allocator.free(out);
    var p = Parser{ .s = doc, .i = 0, .out = out, .on = 0 };
    if (!p.parseDoc()) return error.InvalidJson;
    total_len += p.on;
    total_hash += fnv1a32(out[0..p.on]);
  }
  var buf: [64]u8 = undefined;
  const text = try std.fmt.bufPrint(&buf, "{d} {d}\n", .{ total_len, total_hash });
  try writeAll(text);
}
