import ValidateAggregateCore

private partial def readStdinAll : IO ByteArray := do
  let stdin ← IO.getStdin
  let rec go (acc : ByteArray) : IO ByteArray := do
    let chunk ← stdin.read 65536
    if chunk.isEmpty then pure acc else go (acc ++ chunk)
  go ByteArray.empty

open Lore.ValidateAggregate in
def main : IO Unit := do
  let bytes ← readStdinAll
  let input ← match String.fromUTF8? bytes with
    | some s => pure s
    | none => throw (IO.userError "stdin is not valid UTF-8")
  match validateSource input with
  | .ok p =>
      IO.println s!"accept: {p.code.size} instructions (aggregate)"
  | .error msg =>
      IO.eprintln s!"reject: {msg}"
      IO.Process.exit 1
