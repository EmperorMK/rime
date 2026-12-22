enum Op {
    Lit(i64),
    Add,
    Mul,
}

fn apply(op: Op, acc: i64) -> i64 {
    match op {
        Op::Lit(v) => v,
        Op::Add => acc + 3,
        Op::Mul => acc * 2,
    }
}

fn main() {
    let mut acc: i64 = 0;
    let mut i: i64 = 0;
    while i < 500000 {
        acc = apply(Op::Lit(i), acc);
        acc = apply(Op::Add, acc);
        acc = apply(Op::Mul, acc);
        i += 1;
    }
    println!("{}", acc);
}
