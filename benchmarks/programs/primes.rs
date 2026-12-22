fn is_prime(n: i64) -> bool {
    if n < 2 {
        return false;
    }
    let mut d: i64 = 2;
    while d * d <= n {
        if n % d == 0 {
            return false;
        }
        d += 1;
    }
    true
}

fn main() {
    let mut count: i64 = 0;
    let mut i: i64 = 2;
    while i < 100000 {
        if is_prime(i) {
            count += 1;
        }
        i += 1;
    }
    println!("{}", count);
}
