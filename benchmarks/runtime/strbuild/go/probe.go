package main

import (
  "fmt"
  "os"
  "runtime"
  "runtime/debug"
  "strconv"
)

var pieces = [4]string{"alpha", "beta", "gamma", "delta"}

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
  s := ""
  x := a
  for i := uint64(0); i < n; i++ {
    x = (x*1103515245 + 12345) % 2147483647
    s += pieces[x%4]
  }
  var h uint64 = 2166136261
  for i := 0; i < len(s); i++ {
    h = ((h ^ uint64(s[i])) * 16777619) & 4294967295
  }
  runtime.ReadMemStats(&m1)
  fmt.Printf("%d %d\n", len(s), h)
  fmt.Printf("alloc_bytes=%d\n", m1.TotalAlloc-m0.TotalAlloc)
}
