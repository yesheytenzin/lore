package main

import (
  "fmt"
  "os"
  "strconv"
)

type Node struct {
  v    uint64
  next *Node
}

func main() {
  a, err := strconv.ParseUint(os.Args[1], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  n, err := strconv.ParseUint(os.Args[2], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  var head *Node
  for i := uint64(0); i < n; i++ {
    head = &Node{v: i + a, next: head}
  }
  var acc uint64
  for cur := head; cur != nil; cur = cur.next {
    acc += cur.v
  }
  fmt.Printf("%d\n", acc)
}
