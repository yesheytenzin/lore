package main

import (
  "fmt"
  "os"
  "runtime"
  "runtime/debug"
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
  debug.SetGCPercent(-1)
  var m0, m1 runtime.MemStats
  runtime.ReadMemStats(&m0)
  var acc uint64
  for i := uint64(0); i < n; i++ {
    q := new(uint64)
    *q = i + a
    sink = q
    acc ^= *q
  }
  runtime.ReadMemStats(&m1)
  if sink == nil {
    os.Exit(1)
  }
  acc ^= a
  fmt.Printf("%d\n", acc)
  fmt.Printf("alloc_bytes=%d\n", m1.TotalAlloc-m0.TotalAlloc)
}
