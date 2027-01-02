use std::env;

const N: usize = 256;

fn sift(a: &mut [u64], start: i32, end: i32) {
    let mut root = start;
    loop {
        let child = root * 2 + 1;
        if child > end {
            return;
        }
        let mut swap_i = root;
        if a[swap_i as usize] < a[child as usize] {
            swap_i = child;
        }
        if child + 1 <= end && a[swap_i as usize] < a[(child + 1) as usize] {
            swap_i = child + 1;
        }
        if swap_i == root {
            return;
        }
        a.swap(root as usize, swap_i as usize);
        root = swap_i;
    }
}

fn heap_sort(a: &mut [u64], n: i32) {
    let mut start = n / 2 - 1;
    while start >= 0 {
        sift(a, start, n - 1);
        start -= 1;
    }
    let mut end = n - 1;
    while end > 0 {
        a.swap(0, end as usize);
        end -= 1;
        sift(a, 0, end);
    }
}

fn main() {
    let mut it = env::args().skip(1);
    let seed: u64 = it.next().expect("seed").parse().expect("u64 seed");
    let rounds: u64 = it.next().expect("rounds").parse().expect("u64 rounds");
    let mut a = [0u64; N];
    let mut acc: u64 = 0;
    let mut x = seed;
    for _ in 0..rounds {
        for i in 0..N {
            x = (x * 1103515245 + 12345) % 2147483647;
            a[i] = x % 100000;
        }
        heap_sort(&mut a, N as i32);
        let mut sum: u64 = 0;
        for v in a.iter() {
            sum += *v;
        }
        acc = (acc * 1000003 + sum) % 1000000007;
    }
    println!("{}", acc);
}
