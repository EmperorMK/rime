fn steps(n: i64) -> i64 {
    let mut x = n;
    let mut s: i64 = 0;
    while x != 1 {
        if x % 2 == 0 {
            x = x / 2;
        } else {
            x = 3 * x + 1;
        }
        s += 1;
    }
    s
}

fn main() {
    let mut best: i64 = 0;
    let mut best_n: i64 = 0;
    let mut i: i64 = 1;
    while i < 1000000 {
        let s = steps(i);
        if s > best {
            best = s;
            best_n = i;
        }
        i += 1;
    }
    println!("{}", best_n);
    println!("{}", best);
}
