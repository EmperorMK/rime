package main

import "fmt"

func steps(n int64) int64 {
	x := n
	var s int64 = 0
	for x != 1 {
		if x%2 == 0 {
			x = x / 2
		} else {
			x = 3*x + 1
		}
		s += 1
	}
	return s
}

func main() {
	var best int64 = 0
	var bestN int64 = 0
	i := int64(1)
	for i < 1000000 {
		s := steps(i)
		if s > best {
			best = s
			bestN = i
		}
		i += 1
	}
	fmt.Println(bestN)
	fmt.Println(best)
}
