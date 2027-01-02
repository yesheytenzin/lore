package main

import (
  "fmt"
  "os"
  "strconv"
)

const n = 20

func main() {
  seed, err := strconv.ParseUint(os.Args[1], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  rounds, err := strconv.ParseUint(os.Args[2], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  var a [n * n]float64
  var b [n * n]float64
  var c [n * n]float64
  var acc int64
  for r := uint64(0); r < rounds; r++ {
    for i := 0; i < n; i++ {
      for j := 0; j < n; j++ {
        av := (uint64(i)*31 + uint64(j)*17 + r*13 + seed) % 89
        bv := (uint64(i)*19 + uint64(j)*29 + r*7 + seed*3) % 83
        a[i*n+j] = float64(av)
        b[i*n+j] = float64(bv)
      }
    }
    for i := 0; i < n; i++ {
      for j := 0; j < n; j++ {
        s := 0.0
        for k := 0; k < n; k++ {
          s += a[i*n+k] * b[k*n+j]
        }
        c[i*n+j] = s
      }
    }
    for i := 0; i < n; i++ {
      for j := 0; j < n; j++ {
        acc = (acc + int64(c[i*n+j])) % 1000000007
      }
    }
  }
  fmt.Printf("%d\n", acc)
}
