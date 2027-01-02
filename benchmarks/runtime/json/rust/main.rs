use std::env;

struct Parser<'a> {
    s: &'a [u8],
    i: usize,
    out: Vec<u8>,
}

impl<'a> Parser<'a> {
    fn new(s: &'a str) -> Self {
        Parser { s: s.as_bytes(), i: 0, out: Vec::with_capacity(s.len()) }
    }

    fn skip_ws(&mut self) {
        while self.i < self.s.len() {
            let c = self.s[self.i];
            if c == b' ' || c == b'\n' || c == b'\r' || c == b'\t' {
                self.i += 1;
            } else {
                break;
            }
        }
    }

    fn put(&mut self, c: u8) {
        self.out.push(c);
    }

    fn match_lit(&mut self, lit: &[u8]) -> bool {
        if self.i + lit.len() > self.s.len() || &self.s[self.i..self.i + lit.len()] != lit {
            return false;
        }
        self.out.extend_from_slice(lit);
        self.i += lit.len();
        true
    }

    fn parse_string(&mut self) -> bool {
        if self.i >= self.s.len() || self.s[self.i] != b'"' {
            return false;
        }
        self.put(self.s[self.i]);
        self.i += 1;
        while self.i < self.s.len() {
            let c = self.s[self.i];
            self.i += 1;
            self.put(c);
            if c == b'\\' {
                if self.i >= self.s.len() {
                    return false;
                }
                self.put(self.s[self.i]);
                self.i += 1;
            } else if c == b'"' {
                return true;
            }
        }
        false
    }

    fn parse_number(&mut self) -> bool {
        if self.i < self.s.len() && self.s[self.i] == b'-' {
            self.put(self.s[self.i]);
            self.i += 1;
        }
        if self.i >= self.s.len() || !self.s[self.i].is_ascii_digit() {
            return false;
        }
        self.put(self.s[self.i]);
        self.i += 1;
        while self.i < self.s.len() && self.s[self.i].is_ascii_digit() {
            self.put(self.s[self.i]);
            self.i += 1;
        }
        if self.i < self.s.len() && self.s[self.i] == b'.' {
            self.put(self.s[self.i]);
            self.i += 1;
            if self.i >= self.s.len() || !self.s[self.i].is_ascii_digit() {
                return false;
            }
            while self.i < self.s.len() && self.s[self.i].is_ascii_digit() {
                self.put(self.s[self.i]);
                self.i += 1;
            }
        }
        if self.i < self.s.len() && (self.s[self.i] == b'e' || self.s[self.i] == b'E') {
            self.put(self.s[self.i]);
            self.i += 1;
            if self.i < self.s.len() && (self.s[self.i] == b'+' || self.s[self.i] == b'-') {
                self.put(self.s[self.i]);
                self.i += 1;
            }
            if self.i >= self.s.len() || !self.s[self.i].is_ascii_digit() {
                return false;
            }
            while self.i < self.s.len() && self.s[self.i].is_ascii_digit() {
                self.put(self.s[self.i]);
                self.i += 1;
            }
        }
        true
    }

    fn parse_value(&mut self) -> bool {
        self.skip_ws();
        if self.i >= self.s.len() {
            return false;
        }
        let c = self.s[self.i];
        if c == b'"' {
            return self.parse_string();
        }
        if c == b'{' {
            return self.parse_object();
        }
        if c == b'[' {
            return self.parse_array();
        }
        if c == b't' {
            return self.match_lit(b"true");
        }
        if c == b'f' {
            return self.match_lit(b"false");
        }
        if c == b'n' {
            return self.match_lit(b"null");
        }
        if c == b'-' || c.is_ascii_digit() {
            return self.parse_number();
        }
        false
    }

    fn parse_array(&mut self) -> bool {
        self.put(b'[');
        self.i += 1;
        self.skip_ws();
        if self.i < self.s.len() && self.s[self.i] == b']' {
            self.put(b']');
            self.i += 1;
            return true;
        }
        loop {
            if !self.parse_value() {
                return false;
            }
            self.skip_ws();
            if self.i >= self.s.len() {
                return false;
            }
            if self.s[self.i] == b',' {
                self.put(b',');
                self.i += 1;
                continue;
            }
            if self.s[self.i] == b']' {
                self.put(b']');
                self.i += 1;
                return true;
            }
            return false;
        }
    }

    fn parse_object(&mut self) -> bool {
        self.put(b'{');
        self.i += 1;
        self.skip_ws();
        if self.i < self.s.len() && self.s[self.i] == b'}' {
            self.put(b'}');
            self.i += 1;
            return true;
        }
        loop {
            self.skip_ws();
            if !self.parse_string() {
                return false;
            }
            self.skip_ws();
            if self.i >= self.s.len() || self.s[self.i] != b':' {
                return false;
            }
            self.put(b':');
            self.i += 1;
            if !self.parse_value() {
                return false;
            }
            self.skip_ws();
            if self.i >= self.s.len() {
                return false;
            }
            if self.s[self.i] == b',' {
                self.put(b',');
                self.i += 1;
                continue;
            }
            if self.s[self.i] == b'}' {
                self.put(b'}');
                self.i += 1;
                return true;
            }
            return false;
        }
    }

    fn parse_doc(&mut self) -> bool {
        if !self.parse_value() {
            return false;
        }
        self.skip_ws();
        self.i == self.s.len()
    }
}

fn fnv1a32(bytes: &[u8]) -> u64 {
    let mut h: u64 = 0x811c9dc5;
    for b in bytes {
        h = ((h ^ (*b as u64)) * 16777619) & 0xffffffff;
    }
    h
}

fn main() {
    let mut it = env::args().skip(1);
    let doc = it.next().expect("json doc");
    let rounds: u64 = it.next().expect("rounds").parse().expect("u64 rounds");
    let mut total_len: u64 = 0;
    let mut total_hash: u64 = 0;
    for _ in 0..rounds {
        let mut p = Parser::new(&doc);
        if !p.parse_doc() {
            std::process::exit(1);
        }
        total_len += p.out.len() as u64;
        total_hash += fnv1a32(&p.out);
    }
    println!("{} {}", total_len, total_hash);
}
