package main

import "fmt"

func isPrime(n int64) bool {
	if n < 2 {
		return false
	}
	d := int64(2)
	for d*d <= n {
		if n%d == 0 {
			return false
		}
		d += 1
	}
	return true
}

func main() {
	var count int64 = 0
	i := int64(2)
	for i < 100000 {
		if isPrime(i) {
			count += 1
		}
		i += 1
	}
	fmt.Println(count)
}
