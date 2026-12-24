# Choosing an effort field

Verified on 24 December 2026 UTC with this revision's C++ contracts. The adapter builds a request. The actual computation, output and any charge depend on the provider. Keep the user's requested level separate from the value selected by an application and from the serialized request.

## Read the result

For an `op: request` on a chat route, inspect the returned envelope before transport.

| Property | Meaning |
| --- | --- |
| `effortField`, `effortValue` | Path and exact string representation in the final request. A numeric thinking budget is rendered in decimal. If absent, the SDK has no parameter to report. |
| `thinkingType` | Explicit thinking type when present. Some models use an implicit default. |
| `effortSource` | `native` sends the selected label, `mapped` converts it, `default` defers to the endpoint, `unmapped` has no native preset, `custom` comes from an override and `limited` indicates insufficient output headroom for the preset. |
| `appliedEffort` | Normalized setting. A positive numeric budget is called `budget`. Inspect `effortValue` for its actual size. A provider can override or ignore a setting. |
| `outputLimit` | Positive integer limit supplied to the API when available. The limit may include reasoning. |
| `compatibilityIssue` | A detected incompatibility for a known default endpoint. Stop before dispatch and let the user correct the setting. Do not change their URL, send to another account or silently remove a tool. |

For example, a request for Max with GPT-6.3 Astra uses `reasoning.effort=max` in Responses. The Chat Completions path maps this to `reasoning_effort=xhigh` for text. Tools with that model require Responses at the official service. Tool-capable custom gateways may differ. A setting of `auto` passed to this library leaves the field out unless explicitly overridden. A host can resolve Auto to a level before invoking the library.

## Field policy

- **OpenAI.** See the [reasoning guide](https://developers.openai.com/api/docs/guides/reasoning) and [deployment checklist](https://developers.openai.com/api/docs/guides/deployment-checklist). On selected GPT-6 routes, tool availability also depends on API format. Some sampling options conflict with reasoning. Do not treat each numeric knob as independently supported.
- **Anthropic.** The [thinking configuration](https://platform.claude.com/docs/en/build-with-claude/thinking/reference/configuration) and [effort setting](https://platform.claude.com/docs/en/build-with-claude/effort) are separate. Requesting an explicit thinking level for Opus 4.6 through 4.8 or Sonnet 4.6 adds adaptive thinking. The adapter uses the Messages version 2023-06-01. Sampling and forced tool selection may be limited. See [tool definitions](https://platform.claude.com/docs/en/agents-and-tools/tool-use/define-tools).
- **Gemini.** The [thinking table](https://aistudio.google.com/docs/thinking#thinking-levels) distinguishes models that support XHIGH from models that stop at HIGH. The [generateContent budget guide](https://aistudio.google.com/docs/thinking?generate-content=true#set-budget) describes numeric budgets. For Flash-Lite 2.5 the local presets for Low through Max are 512, 1,024, 2,048 and 3,072 tokens. A smaller output cap reduces the budget to at most three quarters of that cap. If the result is below 512, no positive budget is set. These are SDK choices. The reserve does not guarantee generation length.
- **DeepSeek.** The [thinking guide](https://api-docs.deepseek.com/guides/thinking_mode/) maps several compatibility values to native settings and describes continuation requirements for tools. Keep a matching context handle for outstanding tool calls. A fresh exchange may lack earlier native state. Do not manufacture it, log it or copy a live handle to another endpoint. A narrow Flash test with a prior visible answer and an advertised tool succeeded both with and without actually calling the tool. That observation cannot guarantee every gateway or history will be accepted.

Canonical endpoints use the corresponding output cap and sampling names. Adjacent keys under `reasoning`, `output_config`, `thinking` and `generationConfig` merge without erasing defaults. Explicit conflicting limits are rejected. A named model can be served through a gateway that interprets it differently. Unrecognized identifiers omit the native preset. The host decides whether to provide a prompt hint. Treat public model discovery as separate from account-level access.

## Validation

Build with `AIP_BUILD_TESTS=ON`, `AIP_BUILD_EXAMPLE=ON` and `AIP_BUILD_BENCHMARK=ON`. Run CTest, then `aip_benchmark`. Both static and shared Release libraries passed the C ABI and contract checks on an ARM64 Mac. A separately configured CMake project consumed each installed library. The sanitizer run used AddressSanitizer and UndefinedBehaviorSanitizer. The examples are synthetic and require no credentials. Review the [validation record](validation.md) before comparing performance between machines.
