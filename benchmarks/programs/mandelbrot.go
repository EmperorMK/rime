package main

import "fmt"

func main() {
	var count int64 = 0
	y := int64(-256)
	for y < 256 {
		x := int64(-256)
		for x < 256 {
			cr := float64(x) / 128.0
			ci := float64(y) / 128.0
			zr := 0.0
			zi := 0.0
			var iter int64 = 0
			for iter < 100 {
				zr2 := zr * zr
				zi2 := zi * zi
				if zr2+zi2 > 4.0 {
					break
				}
				zi = 2.0*zr*zi + ci
				zr = zr2 - zi2 + cr
				iter += 1
			}
			if iter == 100 {
				count += 1
			}
			x += 1
		}
		y += 1
	}
	fmt.Println(count)
}
