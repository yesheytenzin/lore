package main

import (
  "fmt"
  "os"
  "strconv"
)

func main() {
  a, err := strconv.ParseUint(os.Args[1], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  n, err := strconv.ParseUint(os.Args[2], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  x := a
  var h uint64 = 2166136261
  for i := uint64(0); i < n; i++ {
    x = (x*1103515245 + 12345) % 2147483647
    b := x & 255
    h = ((h ^ b) * 16777619) & 4294967295
  }
  fmt.Printf("%d\n", h)
}
