# SystemVerilog formatter starter corpus

Original, deliberately inconsistently formatted examples. Each file is intended to be parsed independently; no common compilation unit is required. The incomplete editor buffer is intentionally invalid. The examples have not been validated with a SystemVerilog parser or synthesis tool. This is a starter subset, not exhaustive language coverage.

Suggested checks: parse before and after, compare non-trivia tokens (including macro-sensitive boundaries), preserve comments and literals, check idempotence, and add manually reviewed golden outputs once formatting rules are chosen. Keep invalid input tests separate from valid syntax tests.
