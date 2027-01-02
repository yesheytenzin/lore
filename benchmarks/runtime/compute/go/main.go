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
  for i := uint64(0); i < n; i++ {
    x = (x*1103515245 + 12345) % 2147483647
  }
  fmt.Printf("%d\n", x)
}
