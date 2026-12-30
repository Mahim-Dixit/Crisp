# CRISP decoder fuzzing

## Scope

The optional `crisp_decoder_fuzz` target uses LLVM libFuzzer with AddressSanitizer and UndefinedBehaviorSanitizer. Its entry point exercises:

- request and response frame decoding;
- recursive typed-value decoding from both frame payloads and arbitrary byte strings;
- typed path decoding from both frame payloads and arbitrary byte strings.

The harness treats documented parser exceptions as rejected inputs. Sanitizer findings, crashes, timeouts, excessive memory use, and unexpected process termination remain bugs and should fail the campaign.

This target does **not** fuzz HTTP request parsing, WAL/checkpoint recovery, custom-type application handlers, or the React/TypeScript codec. The CI job runs a short 20-second smoke campaign to verify the harness builds and executes; it is not a security audit or a substitute for sustained fuzzing.

## Build and run

Use a recent Clang toolchain with libFuzzer support:

```bash
CC=clang CXX=clang++ cmake -S . -B build-fuzz \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DCRISP_BUILD_TESTS=OFF \
  -DCRISP_BUILD_FUZZERS=ON
cmake --build build-fuzz --target crisp_decoder_fuzz --parallel 2
mkdir -p fuzz-corpus
./build-fuzz/crisp_decoder_fuzz \
  -max_total_time=3600 \
  -timeout=5 \
  -rss_limit_mb=2048 \
  -max_len=1048576 \
  fuzz-corpus
```

libFuzzer writes newly discovered corpus entries into the supplied corpus directory and writes crash/timeout artifacts to the working directory by default. Preserve interesting corpus entries with the corresponding source revision and toolchain metadata. Review and minimize any reproducer before adding it to the repository.

## Suggested campaign practice

1. Run the 20-second CI smoke test on every change to the parser or wire format.
2. Run a longer campaign (at least one hour) before a release candidate, with a clean corpus and a second campaign using the accumulated regression corpus.
3. Retain every minimized crashing input as a regression artifact and add a deterministic unit test when practical.
4. Track coverage and campaign duration by commit; a clean short run does not establish parser safety.
5. Fuzz WAL/checkpoint recovery separately with isolated temporary directories and process-restart orchestration before claiming persistence fuzz coverage.

## Deterministic regression coverage

The native unit suite also runs a deterministic 8,192-sample malformed-input smoke test against frame and recursive value decoding. That test provides repeatable regression coverage under the normal GCC/MSVC and ASan/UBSan test jobs; it is separate from this coverage-guided Clang target.
