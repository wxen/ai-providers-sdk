# Change log

## Unreleased

- Check all bytes of [length-delimited JSON](docs/integration.md#length-delimited-input), including decoded function argument strings and streamed event data. Preserve valid JSON escapes and the existing C string interface.

- Preserve native Messages ordinary input, cache reads and cache writes if a relay also reports compatibility counters. Apply later native corrections, including zero. The decoder changes no request fields.

- Report [tool-free DeepSeek length stops](docs/providers.md#deepseek-length-stops) from the decoder. This additive signal never authorizes a retry and leaves request JSON and the C ABI unchanged.

- Build request and event JSON without rescanning preceding siblings. Preserve duplicate-key rejection, depth limits, UTF-8 validation and the existing C ABI. Add a long conversation round trip.

- Add opt-in [ephemeral Messages cache markers](docs/providers.md#messages-prompt-caching) for a stable prefix or the complete conversation. The SDK default remains off.
- Decode chat catalog arrays and keep speech capability filtering separate. Reject malformed catalog envelopes and filter duplicate entries.
- Distinguish explicit billing failures from a generic HTTP rejection. Reject conflicting Responses output and error fields as a provider error. [Host integration](docs/providers.md#model-rejection-diagnostics)
- Preserve reported GPT-Live duration and validate the explicit duration range for Gemini Omni 1.2 Flash. Existing C ABI entry points are unchanged.

- 2026-12-26 UTC. Give the Gemini token ceiling static storage so MSVC can use it in a captureless lambda. The bound and usage arithmetic are unchanged.

- 2026-12-26 UTC. Classify explicit Responses credit failures as `quota` even in HTTP 200 streams. Previously they collapsed to `provider_error` and an eligible backup key was never considered. Pass the new failure to the existing route decision and respect its replay guard. This does not infer credit from message text, change credentials, or retry a completed action. [Provider contract](docs/providers.md)

- 2026-12-26 UTC. Separate OpenAI Responses cache reads, writes, retention buckets and ordinary input. Add opt-in developer message placement on verified direct GPT-6.2 and GPT-6.3 models and bind it to the tool exchange. See [cache accounting](docs/responses-cache.md).

- Preserve provider item order across stateless Responses tool exchanges and account for the replayed assistant representation.

* Add opt-in [Messages continuation](docs/resumption.md) for eligible Claude API requests. Keep complete assistant blocks in provider order, distinguish a paused response from a finished turn, and delay client calls until a confirmed tool stop. Ordinary requests retain their original wire settings. The C ABI version remains 1.

* Keep bounded single-argument page references in closing evidence. Ignore unknown, mixed or malformed reference fields.
* Add a final-answer projection for resolved DeepSeek tool results, reject unstructured leading call syntax and preserve the provider-reported input cache split.

* 2026-12-26 UTC — Add DeepSeek v1 text search and single-page fetch to [web operations](docs/web.md). These calls use an explicit key at the official origin and leave chat requests unchanged. Validation used offline fixtures.

## 0.1.1 · 2026-12-24

* 2026-12-24 UTC — Add opt-in [web operations](docs/web.md) for Exa Search and Contents, Tavily Search and Extract, and Brave Web Search v1. Preserve the legacy Exa contract and C ABI. Cover explicit keyless access, URL attribution, partial failures and UTF-8 limits with offline fixtures.
* Report the final serialized effort, output limit and compatibility issues. Keep adjacent custom request settings, add adaptive thinking where required and support named Gemini levels and Flash-Lite numeric budgets. See [effort fields](docs/effort.md).

* 2026-12-24 UTC — Add read-only Linux, macOS and Windows CI for synthetic provider contracts, C ABI compatibility, static and shared builds, and package installation.
* Parse Gemini video responses directly from Interactions steps and ignore video inputs from earlier turns.

## 0.1.0 · 2026-12-24

* Added the C++17 provider library, C ABI, optional per-task continuity contexts and streaming decoder.
* Mapped chat and tool history to Responses, Chat Completions, Messages, DeepSeek and Gemini. Added image, video, Live WebSocket, speech, transcription and search adapters.
* Added explicit transport retry and proxy-auth decisions, default-off early tool delivery and completion checks that follow provider-specific signals.
* Added real-client integration notes, synthetic contract tests, a standalone benchmark, installation targets, localized overview diagrams and a maintenance checklist.
