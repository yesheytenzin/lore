package main

import (
  "fmt"
  "os"
  "strconv"
)

const n = 256

func sift(a []uint64, start int, end int) {
  root := start
  for {
    child := root*2 + 1
    if child > end {
      return
    }
    swapI := root
    if a[swapI] < a[child] {
      swapI = child
    }
    if child+1 <= end && a[swapI] < a[child+1] {
      swapI = child + 1
    }
    if swapI == root {
      return
    }
    a[root], a[swapI] = a[swapI], a[root]
    root = swapI
  }
}

func heapSort(a []uint64, size int) {
  start := size/2 - 1
  for start >= 0 {
    sift(a, start, size-1)
    start--
  }
  end := size - 1
  for end > 0 {
    a[0], a[end] = a[end], a[0]
    end--
    sift(a, 0, end)
  }
}

func main() {
  seed, err := strconv.ParseUint(os.Args[1], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  rounds, err := strconv.ParseUint(os.Args[2], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  var a [n]uint64
  var acc uint64
  x := seed
  for r := uint64(0); r < rounds; r++ {
    for i := 0; i < n; i++ {
      x = (x*1103515245 + 12345) % 2147483647
      a[i] = x % 100000
    }
    heapSort(a[:], n)
    var sum uint64
    for _, v := range a {
      sum += v
    }
    acc = (acc*1000003 + sum) % 1000000007
  }
  fmt.Printf("%d\n", acc)
}
