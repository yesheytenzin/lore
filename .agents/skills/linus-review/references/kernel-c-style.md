# Linux Kernel C Style — Quick Reference

Companion to the `linus-review` skill. Normative source:
https://docs.kernel.org/process/coding-style.html

## Formatting
- Tabs are 8 characters; indentation is always tabs, never spaces.
- Preferred line length 80 columns (up to 100 only if breaking hides information).
- Opening brace on the same line for `if`/`for`/`while`/`switch`; on its own
  line for functions.
- `switch` and its `case` labels align in the same column.
- One statement per line; never put multiple assignments on one line.
- No trailing whitespace; keep files LF-terminated.
- Space after keywords (`if`, `for`, `while`, `return`, `sizeof`), not after
  function names.

## Functions and control flow
- Functions short and sweet: one thing, one or two screenfuls (80x24).
- Maximum function length is inversely proportional to complexity.
- More than ~3 levels of indentation means the function needs redesign
  (early returns, helper functions, or a better data model).
- Centralized exit (`goto out;`) is fine for cleanup and keeps one exit path
  per resource.

## Naming, comments, constants
- Descriptive lowercase names; avoid cryptic acronyms and Hungarian notation.
- Comments say WHAT and WHY, never HOW; update comments when code changes.
- Named constants instead of magic numbers.
- Public functions document side effects, ownership, and error semantics.

## Correctness and safety
- No fatal assertions for recoverable/user-controlled conditions; return an
  error.
- Shared mutable state needs correct synchronization; no data races.
- Never return pointers/references to stack objects.
- Check all allocations and error paths; free in reverse order.
- Avoid putting large objects on the stack.
- Treat compiler warnings as defects; build with `-Wall -Wextra -Werror`.

## Patch hygiene
- One logical change per patch; bisectable history.
- Commit message explains WHY, not just what.
- No unrelated reformatting, renames, or drive-by cleanups.
- Test the change before sending; include a test for new paths.
- Never break existing userspace/ABI/file formats/CLI flags without a
  compatibility or migration path.
- Performance claims need before/after numbers on real workloads, not
  best-case microbenchmarks.

## Good taste
- The best fix removes a special case by fixing the data structure instead of
  adding another `if`. Canonical example: pointer-to-pointer linked-list
  removal (https://github.com/mkirchner/linked-list-good-taste).
- "Bad programmers worry about the code. Good programmers worry about data
  structures and their relationships."
- "Talk is cheap. Show me the code."

## Submitting patches
https://www.kernel.org/doc/html/latest/process/submitting-patches.html
- Run `scripts/checkpatch.pl` on the patch before sending.
- Separate logical changes; sign off; describe the problem being solved.
