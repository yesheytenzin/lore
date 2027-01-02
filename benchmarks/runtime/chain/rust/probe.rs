use std::alloc::{GlobalAlloc, Layout, System};
use std::env;
use std::ffi::c_void;
use std::sync::atomic::{AtomicU64, Ordering};

extern "C" {
    fn malloc_usable_size(p: *mut c_void) -> usize;
}

struct Counting;
static ALLOC_BYTES: AtomicU64 = AtomicU64::new(0);

unsafe impl GlobalAlloc for Counting {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        let p = System.alloc(layout);
        if !p.is_null() {
            ALLOC_BYTES.fetch_add(malloc_usable_size(p as *mut c_void) as u64,
                                  Ordering::Relaxed);
        }
        p
    }
    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        System.dealloc(ptr, layout);
    }
    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        let p = System.realloc(ptr, layout, new_size);
        if !p.is_null() {
            ALLOC_BYTES.fetch_add(malloc_usable_size(p as *mut c_void) as u64,
                                  Ordering::Relaxed);
        }
        p
    }
}

#[global_allocator]
static ALLOCATOR: Counting = Counting;

struct Node {
    v: u64,
    next: Option<Box<Node>>,
}

fn main() {
    let mut it = env::args().skip(1);
    let a: u64 = it.next().expect("a").parse().expect("u64 a");
    let n: u64 = it.next().expect("n").parse().expect("u64 n");
    let start = ALLOC_BYTES.load(Ordering::Relaxed);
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
    let used = ALLOC_BYTES.load(Ordering::Relaxed) - start;
    println!("{}", acc);
    println!("alloc_bytes={}", used);
}
