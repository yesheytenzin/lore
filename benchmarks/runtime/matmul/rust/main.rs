use std::env;

const N: usize = 20;

fn main() {
    let mut it = env::args().skip(1);
    let seed: u64 = it.next().expect("seed").parse().expect("u64 seed");
    let rounds: u64 = it.next().expect("rounds").parse().expect("u64 rounds");
    let mut a = [0.0f64; N * N];
    let mut b = [0.0f64; N * N];
    let mut c = [0.0f64; N * N];
    let mut acc: i64 = 0;
    for r in 0..rounds {
        for i in 0..N {
            for j in 0..N {
                let av = ((i as u64) * 31 + (j as u64) * 17 + r * 13 + seed) % 89;
                let bv = ((i as u64) * 19 + (j as u64) * 29 + r * 7 + seed * 3) % 83;
                a[i * N + j] = av as f64;
                b[i * N + j] = bv as f64;
            }
        }
        for i in 0..N {
            for j in 0..N {
                let mut s = 0.0f64;
                for k in 0..N {
                    s += a[i * N + k] * b[k * N + j];
                }
                c[i * N + j] = s;
            }
        }
        for i in 0..N {
            for j in 0..N {
                acc = (acc + c[i * N + j] as i64) % 1000000007;
            }
        }
    }
    println!("{}", acc);
}
