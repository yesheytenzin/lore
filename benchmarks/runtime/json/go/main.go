package main

import (
  "fmt"
  "os"
  "strconv"
)

type parser struct {
  s   []byte
  i   int
  out []byte
}

func (p *parser) skipWS() {
  for p.i < len(p.s) {
    c := p.s[p.i]
    if c == ' ' || c == '\n' || c == '\r' || c == '\t' {
      p.i++
    } else {
      break
    }
  }
}

func (p *parser) put(c byte) { p.out = append(p.out, c) }

func (p *parser) matchLit(lit string) bool {
  if p.i+len(lit) > len(p.s) || string(p.s[p.i:p.i+len(lit)]) != lit {
    return false
  }
  p.out = append(p.out, lit...)
  p.i += len(lit)
  return true
}

func isDigit(c byte) bool { return c >= '0' && c <= '9' }

func (p *parser) parseString() bool {
  if p.i >= len(p.s) || p.s[p.i] != '"' {
    return false
  }
  p.put(p.s[p.i])
  p.i++
  for p.i < len(p.s) {
    c := p.s[p.i]
    p.i++
    p.put(c)
    if c == '\\' {
      if p.i >= len(p.s) {
        return false
      }
      p.put(p.s[p.i])
      p.i++
    } else if c == '"' {
      return true
    }
  }
  return false
}

func (p *parser) parseNumber() bool {
  if p.i < len(p.s) && p.s[p.i] == '-' {
    p.put(p.s[p.i])
    p.i++
  }
  if p.i >= len(p.s) || !isDigit(p.s[p.i]) {
    return false
  }
  p.put(p.s[p.i])
  p.i++
  for p.i < len(p.s) && isDigit(p.s[p.i]) {
    p.put(p.s[p.i])
    p.i++
  }
  if p.i < len(p.s) && p.s[p.i] == '.' {
    p.put(p.s[p.i])
    p.i++
    if p.i >= len(p.s) || !isDigit(p.s[p.i]) {
      return false
    }
    for p.i < len(p.s) && isDigit(p.s[p.i]) {
      p.put(p.s[p.i])
      p.i++
    }
  }
  if p.i < len(p.s) && (p.s[p.i] == 'e' || p.s[p.i] == 'E') {
    p.put(p.s[p.i])
    p.i++
    if p.i < len(p.s) && (p.s[p.i] == '+' || p.s[p.i] == '-') {
      p.put(p.s[p.i])
      p.i++
    }
    if p.i >= len(p.s) || !isDigit(p.s[p.i]) {
      return false
    }
    for p.i < len(p.s) && isDigit(p.s[p.i]) {
      p.put(p.s[p.i])
      p.i++
    }
  }
  return true
}

func (p *parser) parseValue() bool {
  p.skipWS()
  if p.i >= len(p.s) {
    return false
  }
  c := p.s[p.i]
  if c == '"' {
    return p.parseString()
  }
  if c == '{' {
    return p.parseObject()
  }
  if c == '[' {
    return p.parseArray()
  }
  if c == 't' {
    return p.matchLit("true")
  }
  if c == 'f' {
    return p.matchLit("false")
  }
  if c == 'n' {
    return p.matchLit("null")
  }
  if c == '-' || isDigit(c) {
    return p.parseNumber()
  }
  return false
}

func (p *parser) parseArray() bool {
  p.put('[')
  p.i++
  p.skipWS()
  if p.i < len(p.s) && p.s[p.i] == ']' {
    p.put(']')
    p.i++
    return true
  }
  for {
    if !p.parseValue() {
      return false
    }
    p.skipWS()
    if p.i >= len(p.s) {
      return false
    }
    if p.s[p.i] == ',' {
      p.put(',')
      p.i++
      continue
    }
    if p.s[p.i] == ']' {
      p.put(']')
      p.i++
      return true
    }
    return false
  }
}

func (p *parser) parseObject() bool {
  p.put('{')
  p.i++
  p.skipWS()
  if p.i < len(p.s) && p.s[p.i] == '}' {
    p.put('}')
    p.i++
    return true
  }
  for {
    p.skipWS()
    if !p.parseString() {
      return false
    }
    p.skipWS()
    if p.i >= len(p.s) || p.s[p.i] != ':' {
      return false
    }
    p.put(':')
    p.i++
    if !p.parseValue() {
      return false
    }
    p.skipWS()
    if p.i >= len(p.s) {
      return false
    }
    if p.s[p.i] == ',' {
      p.put(',')
      p.i++
      continue
    }
    if p.s[p.i] == '}' {
      p.put('}')
      p.i++
      return true
    }
    return false
  }
}

func (p *parser) parseDoc() bool {
  if !p.parseValue() {
    return false
  }
  p.skipWS()
  return p.i == len(p.s)
}

func fnv1a32(data []byte) uint64 {
  var h uint64 = 2166136261
  for _, b := range data {
    h = ((h ^ uint64(b)) * 16777619) & 4294967295
  }
  return h
}

func main() {
  doc := os.Args[1]
  rounds, err := strconv.ParseUint(os.Args[2], 10, 64)
  if err != nil {
    os.Exit(2)
  }
  var totalLen uint64
  var totalHash uint64
  for r := uint64(0); r < rounds; r++ {
    p := parser{s: []byte(doc), out: make([]byte, 0, len(doc))}
    if !p.parseDoc() {
      os.Exit(1)
    }
    totalLen += uint64(len(p.out))
    totalHash += fnv1a32(p.out)
  }
  fmt.Printf("%d %d\n", totalLen, totalHash)
}
