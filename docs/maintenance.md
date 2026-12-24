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
* Google [model catalog](https://aistudio.google.com/api-reference/models), [Gemini Omni](https://aistudio.google.com/docs/omni), [Live Interactions](https://aistudio.google.com/docs/live-api/live-interactions) and [Duplex](https://aistudio.google.com/docs/live-api/duplex).
* ElevenLabs [speech](https://elevenlabs.io/docs/api-reference/text-to-speech/convert) and [available models](https://elevenlabs.io/docs/api-reference/models/list).
* Deepgram [models and languages](https://developers.deepgram.com/docs/models-languages-overview) and [Flux](https://developers.deepgram.com/docs/flux/quickstart).
* Exa [search](https://exa.ai/docs/reference/search).
* CloseAI [API roots](https://doc.closeai-asia.com/tutorial/library.html) and [Gemini operation limits](https://doc.closeai-asia.com/tutorial/api/gemini.html). A listed model is not evidence of non-chat API coverage.
