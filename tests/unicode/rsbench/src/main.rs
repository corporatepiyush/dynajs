use std::time::Instant;
use unicode_segmentation::UnicodeSegmentation;
use unicode_width::UnicodeWidthStr;

fn rss_mb() -> f64 {
    let mut r: libc_rusage = unsafe { std::mem::zeroed() };
    unsafe { getrusage(0, &mut r) };
    r.ru_maxrss as f64 / 1048576.0
}

#[repr(C)]
struct libc_rusage {
    a: [i64; 4],
    ru_maxrss: i64,
    b: [i64; 14],
}

extern "C" {
    fn getrusage(who: i32, r: *mut libc_rusage) -> i32;
}

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let b = std::fs::read(&a[1]).unwrap();
    let reps: usize = a[2].parse().unwrap();
    let s = String::from_utf8_lossy(&b).into_owned();
    let n = b.len();
    let inner = 4194304 / n.max(1) + 1;
    let mut best = f64::MAX;
    let mut c = 0usize;
    for _ in 0..reps {
        let t = Instant::now();
        for _ in 0..inner {
            c = std::hint::black_box(&s).graphemes(true).count();
        }
        let d = t.elapsed().as_secs_f64() * 1e3 / inner as f64;
        if d < best {
            best = d;
        }
    }
    println!("rust-segmentation\t{}\t{}\t{}\t{:.4}\t{:.1}\t{:.2}\t{:.1}\t{}", a[1], n, reps, best, n as f64 / 1048576.0 / (best / 1e3), best * 1e6 / c as f64, rss_mb(), c);
    best = f64::MAX;
    let mut w = 0usize;
    for _ in 0..reps {
        let t = Instant::now();
        for _ in 0..inner {
            w = std::hint::black_box(&s).width();
        }
        let d = t.elapsed().as_secs_f64() * 1e3 / inner as f64;
        if d < best {
            best = d;
        }
    }
    println!("rust-unicode-width\t{}\t{}\t{}\t{:.4}\t{:.1}\t{:.2}\t{:.1}\t{}", a[1], n, reps, best, n as f64 / 1048576.0 / (best / 1e3), best * 1e6 / c as f64, rss_mb(), w);
}
