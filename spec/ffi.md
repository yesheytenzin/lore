# 11 — Foreign Function Interface (C ABI)

Normative keywords follow RFC 2119. Lang exposes a small, audited C FFI:
declarations use `extern "C"`, data uses `@repr(c)`, ownership crossing the
boundary is explicit, and all raw-pointer/callback/cast operations occur
inside `unchecked "reason" { ... }` blocks whose prerequisites are discharged
or documented (`07-memory.md` §07.10, `plan/06-safety.md` §4).

## §11.1 `extern "C"` declarations

Implementation status: `extern "C"` declarations and calls are implemented
for the supported C ABI subset (including checked fixed-size array aggregate
parameters/returns on native backends); calls outside `unchecked` are
rejected with `E0200`, unknown ABI strings are rejected with `E0200`, and
unresolved/unsupported shapes fail loudly. `@repr(c)` struct/enum annotations
and deterministic `--emit=c-header` generation are implemented for the
accepted C layout subset (see `§11.2`/`§11.6`); C compile-time layout tests
run in `tests/backend/test_ffi_c.py`. Callback wrappers, variadic C
functions, ownership helper APIs, and Lang-exported `pub extern "C"` function
definitions/C headers consuming them remain planned/deferred as described
below.

- Syntax: `extern "C" fn name(params) -> Ret;` (`§06.10`). The string names
  the ABI; only `"C"` is accepted initially (other ABIs are later additions
  with explicit grammar/rules). Unknown ABI is a compile error.
- `extern` declarations are checked against the target's C ABI (System V
  AMD64 on Linux x86-64, AAPCS64 on Linux ARM64); parameter/return types MUST
  be FFI-safe: primitives with matching C sizes, `@repr(c)` structs/enums,
  raw pointers, function pointers, fixed-size arrays of FFI-safe elements
  (aggregate `struct { T v[N]; }` convention), and documented opaque handles.
  Generic
  extern functions, non-`@repr(c)` aggregates, Lang `str`/views/linear
  resource handles, and enums without a fixed representation are rejected.
- Calling an `extern` function MUST occur inside an `unchecked` block with a
  reason (and `requires` when an invariant is needed); the call site records
  a waiver entry (`§07.10`). Direct calls outside `unchecked` are rejected
  (`E0200`; compiler-internal `extern "lang"` builtins are exempt).
- An `extern` function may be called only after the runtime/linker resolves
  it; unresolved symbols are link errors (exit `1`), not runtime traps.
  `extern` declarations may be `pub` to expose to other modules, but the
  caller-side `unchecked` rule still applies.
- Variadic C functions (`...`) are deferred; if added they require explicit
  argument-promotion rules and an unchecked call site. Calling a declared
  fixed-arity extern with wrong argument count is `E0201`; type mismatch is
  `E0200`.

## §11.2 `@repr(c)` types and layout

- `@repr(c)` annotation (attribute syntax frozen in grammar Phase 1) forces
  C-compatible layout for a struct or enum: field order preserved, C
  alignment/padding rules for the target ABI, tag representation fixed for
  enums (tag type/values documented and checked against a C header test).
  Implementation status: `@repr(c)` is accepted on non-generic, non-empty
  structs (`@repr(c)`) and enums with an explicit `i32`/`u32` tag
  (`@repr(c, u32)`); fixed order and layout are preserved even under
  `--layout=compact`. Accepted fields/payloads are the C ABI primitives
  `bool`, `i32`, `u32`, `i64`, `u64`, `isize`, `usize`, `f64`, raw `ptr[T]`
  (including recursive pointer fields), fixed positive arrays, and other
  `@repr(c)` structs/enums. `str`, views, `Box`, concurrency handles,
  generics, narrow primitives without a distinct native ABI representation
  (`i8`/`i16`/`u8`/`u16`/`f32`), and non-`@repr(c)` nested aggregates are
  rejected with `E0200`.
- `@repr(c)` structs MUST contain only FFI-safe field types (as `§11.1`);
  recursion is only through raw pointers (opaque/incomplete types allowed via
  a forward-declared C type handle). Zero-sized types and Lang-specific
  layout optimizations (niche packing, field reorder) are disabled for
  `@repr(c)`.
- `@repr(c)` enums are allowed only with an explicit fixed tag type (e.g.
  `@repr(c, u32)`) and unit/tuple variants compatible with C tagged unions;
  otherwise they are rejected with a clear error. Plain Lang enums are not
  FFI-safe by default. Implementation status: the declaration/layout order
  `{ tag; variant payload structs... }` is emitted in generated headers and
  checked by C `_Static_assert` layout tests; a true C `union` payload
  representation remains planned.
- Layout verification: generated C headers and a C compile-time layout test
  (`_Static_assert(sizeof/offsetof/alignment)`) MUST run in CI for the
  supported targets; a mismatch is a build/test failure, never silent UB.
  `tests/backend/test_ffi_c.py` compiles a C harness against the generated
  header and exercises layout and calling in both directions on x86-64.
- Opaque C types are represented as named opaque pointer handles
  (`Opaque`/`*c_void`-like wrapper) with no arithmetic; only passing them
  back to the owning C API is allowed in safe wrappers, inside `unchecked`.

## §11.3 Pointers, slices, `str`, and callbacks

- Raw pointers (`Ptr[T]`/`*T` planned syntax) exist only in `unchecked`
  code and FFI signatures; nullability is explicit (`Ptr[T]` vs nullable
  pointer type with a documented representation). Dereference, offset, and
  casts are unchecked primitives with mandatory reason/invariant.
  Implementation status: the accepted spelling is nullable `ptr[T]` with
  `ptr_null[T]()`, `&place` coercion, `*p` load/store/field/index, and
  `p +/- n`; operations outside `unchecked` are `E0207` and null dereference
  traps `R0005` (`docs/pointers.md`).
- Slices across FFI: a Lang view (`view [T]`) is NOT ABI-compatible with a
  C pointer+length pair directly; crossing requires explicit conversion in
  `unchecked` via documented helpers that construct `(ptr, len)` from a
  view (valid only for the call duration unless ownership is transferred) or
  construct a view from C `(ptr, len)` with a precondition that the memory is
  valid and appropriately aligned/alive for the borrowed duration.
- `str`: Lang `str` is a 24-byte UTF-8 header with inline small-string
  storage; it is NOT passed by value to C. Passing requires explicit
  extraction of `(ptr, len)` (bytes pointer + length) inside `unchecked`;
  no NUL terminator is assumed. C strings are converted via explicit helpers
  that copy or borrow with documented lifetime/NUL validation.
- Callbacks: C function pointers use `fn(T...) -> R` with C ABI annotation
  (`extern "C" fn(...)`) plus explicit user-data pointer for state; a Lang
  function can be passed as a callback only if it has C ABI and no
  captures/generics/lifetimes that cannot cross. Callback invocation from C
  into Lang must not unwind/trap across the FFI boundary: a trap under an
  FFI callback is defined to abort (`§08.3`) rather than propagate
  foreign exceptions (no C++ unwinding; no hidden `longjmp`).
- Callback arguments are borrowed only for the duration of the callback call
  unless ownership is explicitly documented/transferred. Storing a callback
  or user-data pointer beyond the call is only via an explicit unchecked
  ownership transfer + lifecycle API (`register`/`unregister` with test).
- Calling conventions/custom ABI attributes (e.g., `stdcall`-like) are
  deferred; only the platform default C ABI is supported initially.

## §11.4 Ownership helper rules at the boundary

- Every FFI interaction MUST state its ownership mode using a documented
  helper/annotation, never implicit:
  - **Borrow for call** (default for pointer/slice arguments in wrappers):
    C must not retain the pointer after the call returns. The wrapper
    documents `borrowed` and tests that no retention occurs; Lang ensures
    the borrowed view outlives the call only.
  - **Transfer to C** (`move`/`into_c`): Lang gives up ownership (linear
    resource consumed; no drop in Lang); C becomes responsible for freeing
    via the documented destructor. Helper consumes the Lang value and returns
    the raw handle; double-free prevention is enforced by linear typing.
  - **Transfer from C** (`from_c`/`adopt`): C gives ownership of a
    pointer/resource to Lang; the wrapper constructs an owning Lang value
    with the matching destructor and `drop` impl. Wrapper must validate
    non-null/preconditions inside `unchecked` with discharged requires.
  - **Borrow from C** (`borrow_c`): Lang creates a view/borrow valid only
    while C guarantees lifetime/synchronization; no drop; escape is
    rejected by origin rules (`§07.3`).
- Allocator pairing: memory allocated by C MUST be freed by the matching C
  allocator/free function (via `into_c`/`from_c` helpers); Lang allocator
  memory MUST NOT be freed by C `free` and vice versa. Helpers accept
  explicit allocator/free function pointers where needed; mismatches are
  prevented by API design and tested with ASan/Valgrind harnesses.
- Out-parameters: C `T*` out-params are wrapped with an unchecked helper
  that requires the pointer is valid for writes and constructs/initializes
  the Lang value; initialization state is checked before returning to safe
  code (no uninitialized read of the output on error paths).
- Error codes from C are mapped explicitly to Lang `Result`/error values in
  wrappers; errno/global state is captured immediately after the call
  (`needs { ... }` where relevant) and never read ambiently later (`§03.4`).

## §11.5 `unchecked` gating and safety

- The only `unchecked` operations are the documented FFI primitives (extern
  call, pointer load/store/offset/cast, slice/str conversion, callback
  conversion, ownership helpers). Each is exposed by an audited stdlib/FFI
  module wrapper with a `requires` precondition where expressible;
  applications SHOULD call wrappers rather than raw primitives.
- Every `unchecked` block in user or stdlib code records its reason and
  waived checks in `build/verify/waivers.json`; `lang verify`/`audit` require
  a discharged precondition or an adjacent invariant + conformance test
  (`§07.10`). CI reports FFI waiver count changes.
- `unchecked` does not relax move/linear/drop checking: a linear C handle
  wrapper must still be consumed exactly once; `into_c` consumes it, and
  forgetting to free/transfer is a compile error. Drop of an owning FFI
  wrapper calls the documented destructor unless the value was transferred.
- Thread safety: FFI wrappers declare `Send`/`Share` based on the C API's
  documented thread guarantees; unsafe opt-ins use `unchecked impl` with
  invariant + TSan tests. Calling non-thread-safe C APIs concurrently from
  safe code must be rejected or require explicit synchronization wrappers.

## §11.6 Header generation and interop testing

- `lang` tooling can emit deterministic C headers from `extern "C"` and
  `@repr(c)` declarations (`lang build --emit=c-header` or package option,
  documented in `tooling.md` §17.3) for C consumers calling Lang-exported
  functions. The generated header includes include guards, `stdint.h`-style
  fixed-width types, correct calling-convention/visibility attributes, and
  no host paths/timestamps (deterministic output). Implementation status:
  `lang build --emit=c-header` is implemented for checked modules; it emits
  include guards, fixed-width types, `LangStr`, fixed-array wrapper structs,
  typedef/definitions for all `@repr(c)` types and `extern "C"`-referenced
  aggregates, and `extern "C"` function prototypes (with C++ linkage guard),
  byte-identically across repeated runs and working directories. Lang
  `pub extern "C" fn` definitions for C consumers to call remain planned.
- Exporting Lang functions to C: a `pub extern "C" fn` definition (syntax
  finalized with the feature) has C ABI and FFI-safe signature; it must not
  let traps unwind into C (abort semantics documented), and any Lang-side
  invariants at the boundary are unchecked obligations with tests.
- Interop tests MUST compile a C harness against generated headers and
  exercise layout, calling, ownership transfer in both directions, callbacks,
  and error mapping on supported Linux targets (x86-64, ARM64). ASan/UBSan
  runs the C side and Lang side together; results are part of `make gate`
  (`plan/06-safety.md` §8).
- FFI feature additions (new ABI string, variadic, custom convention) require
  the design-review process, grammar/spec/feature/diagnostic/test lockstep,
  and trusted-core documentation updates (`plan/06-safety.md` §7).
