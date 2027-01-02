use std::env;

fn main() {
    let mut it = env::args().skip(1);
    let a: u64 = it.next().expect("a").parse().expect("u64 a");
    let n: u64 = it.next().expect("n").parse().expect("u64 n");
    let mut x = a;
    let mut i: u64 = 0;
    while i < n {
        x = (x * 1103515245 + 12345) % 2147483647;
        i += 1;
    }
    println!("{}", x);
}
