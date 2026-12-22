package main

import "fmt"

const (
	opLit = iota
	opAdd
	opMul
)

func apply(kind int, value int64, acc int64) int64 {
	switch kind {
	case opLit:
		return value
	case opAdd:
		return acc + 3
	case opMul:
		return acc * 2
	}
	return acc
}

func main() {
	var acc int64 = 0
	i := int64(0)
	for i < 500000 {
		acc = apply(opLit, i, acc)
		acc = apply(opAdd, 0, acc)
		acc = apply(opMul, 0, acc)
		i += 1
	}
	fmt.Println(acc)
}
