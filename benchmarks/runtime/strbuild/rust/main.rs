use std::env;

const PIECES: [&str; 4] = ["alpha", "beta", "gamma", "delta"];

fn main() {
    let mut it = env::args().skip(1);
    let a: u64 = it.next().expect("a").parse().expect("u64 a");
    let n: u64 = it.next().expect("n").parse().expect("u64 n");
    let mut s = String::new();
    let mut x = a;
    for _ in 0..n {
        x = (x * 1103515245 + 12345) % 2147483647;
        let piece = PIECES[(x % 4) as usize];
        let mut next = String::with_capacity(s.len() + piece.len());
        next.push_str(&s);
        next.push_str(piece);
        s = next;
    }
    let mut h: u64 = 0x811c9dc5;
    for b in s.as_bytes() {
        h = ((h ^ (*b as u64)) * 16777619) & 0xffffffff;
    }
    println!("{} {}", s.len(), h);
}
