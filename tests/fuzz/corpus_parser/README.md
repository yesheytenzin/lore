# Parser fuzz regression corpus

Deterministic seed and minimized malformed-input corpus for
`tests/fuzz/run_parser_fuzz.py` and the C parser harnesses. Each subdirectory
is a harness target; `tests/fuzz/corpus_parser_expect.json` records whether
each tracked case must be accepted or cleanly rejected. Add new minimized
counterexamples here after a fuzz failure.
