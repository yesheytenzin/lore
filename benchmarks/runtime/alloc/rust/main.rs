use std::env;
use std::hint::black_box;

fn main() {
    let mut it = env::args().skip(1);
    let a: u64 = it.next().expect("a").parse().expect("u64 a");
    let n: u64 = it.next().expect("n").parse().expect("u64 n");
    let mut acc: u64 = 0;
    let mut i: u64 = 0;
    while i < n {
        let q = black_box(Box::new(i + a));
        acc ^= *q;
        i += 1;
    }
    println!("{}", acc ^ a);
}
