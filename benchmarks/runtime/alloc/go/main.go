package main

import (
  "fmt"
  "os"
  "strconv"
)

var sink *uint64

func main() {
  a, err := strconv.ParseUint(os.Args[1], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  n, err := strconv.ParseUint(os.Args[2], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  var acc uint64
  for i := uint64(0); i < n; i++ {
    q := new(uint64)
    *q = i + a
    sink = q
    acc ^= *q
  }
  if sink == nil {
    os.Exit(1)
  }
  acc ^= a
  fmt.Printf("%d\n", acc)
}
