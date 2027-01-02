# Effects: `needs`, `provide`, services, and providers

The effects subsystem is implemented in the frontend and lowers to ordinary
function calls before IR generation, so the VM, direct x86-64/AArch64,
fast-dev/fast-AArch64, RISC-V, and LLVM backends all execute the same
rewritten calls.

## Surface

```lore
service Clock {
  fn now() -> i64;
  fn label(x: i64) -> i64;
}

provider FixedClock : Clock {
  fn now() -> i64 { return 42; }
  fn label(x: i64) -> i64 { return x + 1; }
}

fn fixed() -> i64 provide { Clock = FixedClock } {
  return Clock::now() + Clock::label(10);
}
```

- `service Name { ... }` declares a capability label and optional operation
  signatures. `service Name {}` declares a label used only in `needs`/`provide`.
  Operations have no bodies and cannot be generic or declare effects.
- `needs { Service, ... }` is the exported requirement set. Entries resolve to
  declared services through module imports/aliases (`E0100` when unknown).
- `provide { Service, Service = Provider, ... }` marks labels locally
  available and optionally binds a provider implementation. Bindings are
  lexical to the enclosing function/test.
- `provider Name : Service { fn op(...) { ... } }` must implement exactly the
  service's operations with identical parameter modes/types and return type.
  Providers are module items and can be `pub`/imported like other items.
- `Service::op(args...)` calls are checked for the service effect (`E0370` when
  missing) and require a unique provider binding (`E0373` when missing,
  duplicate, or mismatched). They are rewritten to calls of compiler-internal
  provider functions and therefore work without runtime dispatch.

## Diagnostics

| Code | Situation |
| --- | --- |
| `E0370` | Call to a function/method/service operation needs an effect not in the caller's `needs ∪ provide`. |
| `E0373` | Duplicate/conflicting provider binding, missing provider binding, provider target not a service, missing/extra/mismatched provider operation, or generic/effectful provider operation. |
| `E0100` | Unknown service/provider reference or duplicate service/provider/method declaration. |
| `E0371` | Cross-module reference to a private service/provider (via loader privacy rules). |

## Limits

- Services and providers are monomorphic; generic services/providers are
  rejected (`E0373`/`E0200`).
- Provider substitution is local to the declaration whose `provide` binding
  selects it. A function with `needs { Clock }` still needs a local operation
  binding wherever it calls `Clock::now()`; callees do not inherit the
  caller's provider map.
- No implicit ambient capability services are predeclared; programs declare
  services explicitly (empty declarations suffice for pure labels).
- Effect checks cover direct functions, trait/impl method calls, generic bound
  method calls, and monomorphized instances; purity analysis for arbitrary
  contracts is still separate.

## Stdlib capability services

`std::net` exports `pub service Net {}`. Socket operations (`socket`,
`socket_v6`, `bind`, `bind_v6`, `listen`, `accept`, `connect`, `connect_v6`,
`local_port`, `send`, `send_all`, `recv`, `send_to`, `send_to_v6`,
`recv_from`, `recv_from_v6`, `close`) declare `needs { Net }`. `std::http`
network entry points and its shared offline/socket parsers declare
`needs { net::Net }`; callers either propagate the needs clause or provide the
capability explicitly (`fn main() -> i32 provide { net::Net } { ... }`) after
importing `std::net`. Pure numeric address parsing/formatting, URL/request/
response builders, Range/date/Basic-auth helpers, cookie/multipart parsers,
and content decoding remain effect-free. No ambient capability is implicit:
omitting `provide`/`needs` fails at compile time with `E0370`.
