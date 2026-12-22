fn main() {
    let mut count: i64 = 0;
    let mut y: i64 = -256;
    while y < 256 {
        let mut x: i64 = -256;
        while x < 256 {
            let cr = x as f64 / 128.0;
            let ci = y as f64 / 128.0;
            let mut zr: f64 = 0.0;
            let mut zi: f64 = 0.0;
            let mut iter: i64 = 0;
            while iter < 100 {
                let zr2 = zr * zr;
                let zi2 = zi * zi;
                if zr2 + zi2 > 4.0 {
                    break;
                }
                zi = 2.0 * zr * zi + ci;
                zr = zr2 - zi2 + cr;
                iter += 1;
            }
            if iter == 100 {
                count += 1;
            }
            x += 1;
        }
        y += 1;
    }
    println!("{}", count);
}
