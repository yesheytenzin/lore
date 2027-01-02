# json

Arguments are the JSON document text (generated deterministically from
`--seed` by the harness) and `rounds` (from `bench.toml`). Each round
validates the document as one complete JSON value and serializes it in compact
form (whitespace outside strings removed, token spellings preserved), then adds
the compact byte length and the FNV-1a 32-bit hash of the compact bytes to the
totals; output is `total_len total_hash`.

Lore uses the bounded standard-library JSON scanner/serializer
(`json::validate` + `json::compact`). The other languages use an equivalent
recursive-descent JSON parser/serializer over the same RFC 8259 subset that
emits compact bytes into a growable buffer. The generated fixture contains
only simple ASCII strings without escapes and integers/booleans/null, so the
compact byte stream is identical in every language. Runtime-opaque `argv`
passes the document, so compilers cannot fold the repeated validation.
