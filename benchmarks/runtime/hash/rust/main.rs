use std::env;

fn main() {
    let mut it = env::args().skip(1);
    let a: u64 = it.next().expect("a").parse().expect("u64 a");
    let n: u64 = it.next().expect("n").parse().expect("u64 n");
    let mut x = a;
    let mut h: u64 = 0x811c9dc5;
    for _ in 0..n {
        x = (x * 1103515245 + 12345) % 2147483647;
        let b = x & 255;
        h = ((h ^ b) * 16777619) & 0xffffffff;
    }
    println!("{}", h);
}
