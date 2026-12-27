# Validation

## Offline checks

Configure the library as described in the README and run `ctest --test-dir build --output-on-failure`. The test executables also run directly. The C target checks linkage, allocation, null handling and handle ownership. The C++ target covers all adapters, every byte boundary of a multibyte SSE fixture, overlapping tool calls, malformed arguments, provider continuity, proxy-auth decisions, retry guards and concurrent independent streams.

The [web adapter](web.md) fixtures exercise exact service origins and headers, keyless opt-in, unsupported options, unsafe URLs, Unicode query escaping, result budgets, duplicate links and conflicting read statuses. These checks use synthetic payloads. They do not establish live service availability, pricing, DNS behavior or redirect policy.

This release was checked on arm64 macOS with Apple Clang 21 using static and shared builds, separate AddressSanitizer plus UndefinedBehaviorSanitizer and ThreadSanitizer runs, and a clean consumer of the installed CMake targets. The source also compiled into arm64 iOS and simulator objects, Windows x64 and ARM64 COFF objects, and Android ARMv7, ARM64 and x86-64 objects. Cross-compilation confirms source compatibility only. Device transport, permission and playback behavior still need host-level tests.

## Performance

The parser uses the public SAX interface in the pinned JSON library. It constructs each object and array while checking depth and duplicate keys, including equivalent escaped names. The contract suite compares all 12,001 outgoing messages against their inputs. Benchmark a representative history as well as individual stream events. Client-side parsing, model time and rendering should be measured separately.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DAIP_FETCH_JSON=ON -DAIP_BUILD_BENCHMARK=ON
cmake --build build --config Release
./build/aip_benchmark
```

The benchmark processes 100,000 synthetic text events per mode, then feeds one tool argument in 64-byte pieces. Below are medians of five local runs on 2026-12-24. They include the C ABI and JSON result allocation. They do not include a UI, TLS or model latency.

| Early tool delivery | Events/s, one per push | Events/s, 16 per push | 16 KiB arguments | 64 KiB | 256 KiB | 512 KiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Off | 492,824 | 903,785 | 0.65 ms | 2.49 ms | 9.88 ms | 20.91 ms |
| On | 504,934 | 911,147 | 0.64 ms | 2.48 ms | 9.73 ms | 19.59 ms |

Small differences between modes are within run variation. The important property is that the cost grows roughly in proportion to bytes. The decoder parses argument JSON at completion. It does not repeatedly rescan an unfinished object. One local benchmark process peaked at about 7 MiB resident memory. Profile on the target hardware before selecting buffer sizes.

## Live scope

A private integration check used synthetic text and a read-only tool. Streaming requests through OpenAI Responses, a Messages gateway and DeepSeek each yielded one correctly parameterized call, then the expected result after tool replay. The harness split transport data into pieces no larger than 13 bytes. A second host integration used three request rounds per provider for search and arithmetic fixtures.

Model catalogs, a one-result Exa search and WebSocket upgrade handshakes were checked separately. A successful upgrade establishes transport reachability only. No live microphone input, paid image generation, video generation or speech synthesis was used to certify these codecs. No service credentials, connection records or customer payloads are part of this repository.

## Web operation checks on 24 December 2026 UTC

Static, shared and sanitizer builds ran 14,440 C++ checks and the C ABI suite on one Apple Silicon Mac. Two small C consumers linked against separate installed packages. All nine C export names were unchanged. An additional comparison used 4,000 legacy Exa request descriptions and 4,000 stored response fixtures. The old and revised codecs produced identical bytes, including 2,588 error outcomes. Those comparisons measured compatibility of the legacy interface.

A separate host trial sent one keyless Tavily Search request for public documentation. It received HTTP 429 before parsing any result. The host sent no second request and selected no paid credential. Keyless service availability and quotas vary. Neither this observation nor fixture success establishes a live service-level guarantee. The library makes no HTTP calls.
