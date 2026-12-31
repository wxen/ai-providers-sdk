# Maintainer guide

The repository is a reusable wire adapter. Platform code owns credentials, transports, proxy policy, storage, permissions, UI and scheduling. New consumers should pin a release or commit, retain licenses, and run the offline fixture suite in their target toolchains.

## Updating an adapter

1. Recheck the primary references below. Record the date, model family and API version in the change log. Treat mirrors and model catalogs as discovery tools. Validate behavior with a minimal authorized request.
2. Reduce a discrepancy to a synthetic fixture. Remove account names, service credentials, prompts, transcripts, signatures, response IDs and private hostnames. Avoid committing captured payloads.
3. Add a failing test for the provider-specific field, error or event sequence. Keep public response shapes additive. A breaking C ABI or changed replay contract requires a version bump and a migration example.
4. Run the C and C++ tests, small-buffer streaming benchmark, sanitizer builds and an independent consumer build. Compare terminal handling, duplicated output, memory and latency. Test the application on available platforms before publishing.
5. Verify failure paths with mocks. A provider outage should not trigger a retry of an already-started tool or media charge. A proxy failure should not silently alter routing. Check the default response to refusal and certificate errors.
6. Update localized introductions and any changed diagrams. Review the Git index for secrets and third-party notices. Pin the resulting commit in each consumer and verify mirror parity, allowing only the configured default README to differ.

## Incident checklist

| Symptom | First checks | Recovery |
| --- | --- | --- |
| Unknown model or unsupported field | Model catalog, endpoint version, effort profile and account access | Disable the specific profile and keep the last validated release available. |
| Repeated tool call | Inspect event **types**, completion evidence, call index and invocation guard | Disable early calls. Reproduce with synthetic fragmented frames before replaying anything. |
| Missing text or abrupt end | HTTP status, MIME type, terminal event and usage-only tail | Report a truncated stream and offer a manual retry. Retain visible partial text separately. |
| Proxy rejection | Distinguish CONNECT status from the provider status | Verify the route entry and credential. Never conceal a change of exit path. |
| Gateway reports a media model but fails on use | Check operation support separately from catalog listing | Keep the route inactive until a controlled probe succeeds. |

Log only coarse timing, status, adapter version, byte counts, event types, retry decision and anonymous test identifiers. Never collect raw bodies, private continuation state, headers, transcripts or user content as diagnostics.

## Primary references

Reviewed 2026-12-24. These pages describe external interfaces. Provider capabilities and entitlements can change independently of the library.

* OpenAI [Responses and tools](https://developers.openai.com/api/docs/guides/function-calling), [reasoning effort](https://developers.openai.com/api/docs/guides/reasoning), [SSE](https://developers.openai.com/api/docs/guides/streaming-responses), [images](https://developers.openai.com/api/docs/guides/image-generation), [GPT-Live](https://developers.openai.com/api/reference/resources/live/primary-websocket).
* Anthropic [effort](https://platform.claude.com/docs/en/build-with-claude/effort) and [streaming Messages](https://platform.claude.com/docs/en/build-with-claude/streaming). Check the final stop reason before executing a tool.
* DeepSeek [thinking mode](https://api-docs.deepseek.com/guides/thinking_mode/) and [tool calls](https://api-docs.deepseek.com/guides/tool_calls/).
* DeepSeek [Web Search](https://api-docs.deepseek.com/guides/search/) and [Web Fetch](https://api-docs.deepseek.com/guides/fetch/), reviewed 2026-12-26. Check the text search type and bind each single-page response to the original requested URL.
* Google [model catalog](https://aistudio.google.com/api-reference/models), [Gemini Omni](https://aistudio.google.com/docs/omni), [Live Interactions](https://aistudio.google.com/docs/live-api/live-interactions) and [Duplex](https://aistudio.google.com/docs/live-api/duplex).
* ElevenLabs [speech](https://elevenlabs.io/docs/api-reference/text-to-speech/convert) and [available models](https://elevenlabs.io/docs/api-reference/models/list).
* Deepgram [models and languages](https://developers.deepgram.com/docs/models-languages-overview) and [Flux](https://developers.deepgram.com/docs/flux/quickstart).
* Exa [Search](https://exa.ai/docs/reference/search), [Contents](https://exa.ai/docs/reference/get-contents) and [per-URL statuses](https://exa.ai/docs/contents/quickstart).
* Tavily [Search](https://docs.tavily.com/documentation/api-reference/endpoint/search), [Extract](https://docs.tavily.com/documentation/api-reference/endpoint/extract) and [explicit keyless access](https://docs.tavily.com/documentation/keyless). Recheck the keyless header and per-page failures on HTTP 200.
* Brave [Web Search GET](https://api-dashboard.search.brave.com/api-reference/web/search/get). Recheck query limits, percent encoding, the nullable web section and the distinction between page and fetch dates.
* For [web URL handling](web.md#host-responsibilities), review [URI syntax](https://www.rfc-editor.org/rfc/rfc3986.html), [special-use names](https://www.iana.org/assignments/special-use-domain-names) and [OWASP guidance on destination and redirect checks](https://cheatsheetseries.owasp.org/cheatsheets/Server_Side_Request_Forgery_Prevention_Cheat_Sheet.html).
* CloseAI [API roots](https://doc.closeai-asia.com/tutorial/library.html) and [Gemini operation limits](https://doc.closeai-asia.com/tutorial/api/gemini.html). A listed model is not evidence of non-chat API coverage.

## Checking complete JSON values

On 31 December 2026 UTC, the synthetic streaming and argument checks at `5dc3c6b` accepted the first complete value in a length-delimited payload containing a literal zero byte. [RFC 8259, sections 2 and 7](https://www.rfc-editor.org/rfc/rfc8259) define valid whitespace and string escapes. Use `bounded_json` in [the C++ suite](../tests/test.cpp) and the [C consumer](../tests/abi.c) to check the full input. Preserve normal framing, earlier parser errors and successful escaped values. This change applies to the local decoder without requiring any endpoint changes.

Keep a missing completion distinct from a successful tool result. A malformed partial Messages object can produce a truncated turn. A malformed event in other supported formats can return `invalid_json`. Neither signal authorizes execution. When changing the decoder, measure both small event batches and large streamed function arguments with early dispatch on and off.

## Continuous integration

[Native contracts](../.github/workflows/ci.yml) runs on push to `main`, on pull requests and on manual dispatch. The jobs use GitHub-hosted Ubuntu, macOS and Windows runners with read-only repository access. Checkout credentials are not persisted. Only dependency preparation needs public downloads. All test cases are synthetic.

Enable `AIP_BUILD_TESTS` and `AIP_BUILD_EXAMPLE`, disable `AIP_FETCH_JSON` and pass `AIP_JSON_INCLUDE_DIR`. Linux builds the static library. macOS and Windows build the shared library to check symbol visibility and DLL exports. CTest runs the protocol and plain C suites. Configuration also checks that the example compiles and the package installs. Provider connectivity, usage and authentication remain separate checks.

The workflow pins [checkout](https://github.com/actions/checkout/releases/tag/v7.0.1) by commit and [nlohmann/json 3.12.0](https://github.com/nlohmann/json/releases/tag/v3.12.0) by SHA-256. When updating a dependency, verify the release identity, update its URL and digest together, and check all three native jobs. Investigate a hash mismatch before replacing a pin. Keep live credentials and captured user data out of CI.

Allow CMake to select the installed generator. A hosted Windows runner may change Visual Studio versions while keeping the same operating-system label. The macOS job uses the Intel runner to complement local arm64 checks.

## Maintaining paid web and closing requests

Reconfirm the documented API root, operation path, required JSON keys, errors and pricing before updating a web adapter. Test unversioned and versioned origins, wrong services, accidental path doubling, redirects, authentication failures and partial content. Use the same scope for a stream and its final usage record. Keep a missing reading, an explicit zero and an inconsistent split distinguishable.

Require an admitted, complete result for each tool call before building a closing message. Include the original question, public source locator and validated result. Retain checks for mismatched IDs, unsupported metadata, opaque state and non-call text. The host owns consent, attempt accounting and refusal handling. Preserve the last known good pin and reproduce failures with synthetic inputs before investigating an external service.
