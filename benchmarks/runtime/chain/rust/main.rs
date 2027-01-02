use std::env;

struct Node {
    v: u64,
    next: Option<Box<Node>>,
}

fn main() {
    let mut it = env::args().skip(1);
    let a: u64 = it.next().expect("a").parse().expect("u64 a");
    let n: u64 = it.next().expect("n").parse().expect("u64 n");
    let mut head: Option<Box<Node>> = None;
    let mut i: u64 = 0;
    while i < n {
        head = Some(Box::new(Node { v: i + a, next: head }));
        i += 1;
    }
    let mut acc: u64 = 0;
    let mut cur = &head;
    while let Some(node) = cur {
        acc += node.v;
        cur = &node.next;
    }
    std::mem::forget(head);
    println!("{}", acc);
}
