# AI Providers SDK

[English](README.en.md) · [简体中文](README.zh-CN.md) · [日本語](README.ja.md)

A C++17 library with a C interface for local AI applications. Build a provider request from one conversation format, send it through the application's network stack, then read text, tool calls and usage from the response. No background service or account is required to run the library.

[Responses cache accounting](docs/responses-cache.md) distinguishes reads, writes by lifetime and ordinary input. Hosts can opt into a reusable developer prefix on supported direct OpenAI models.

[Messages usage](docs/providers.md#conflicting-usage-counters) keeps ordinary input, cache reads and writes separate when a relay also supplies compatibility fields. A later native correction to zero is preserved.

The [DeepSeek integration](docs/integration.md#deepseek-accounting-and-closure) separates missing cache readings from reported zeroes. A final request can use completed results without offering further tools.

[Handle exhausted credit](docs/providers.md) even when an OpenAI Responses stream starts with HTTP 200. The host decides whether a configured backup key can be used safely.

[Stream decoding](docs/integration.md#length-delimited-input) checks complete JSON events and function arguments before presenting a tool call to the host.

![Requests flow from the app through the SDK to the transport. Validated results return to the app.](docs/media/flow.en.svg)

## What it handles

* OpenAI Responses and Chat Completions, Anthropic Messages, DeepSeek and Gemini. Use a compatible gateway by configuring its API root and a separate credential.
* Tool definitions in MCP or OpenAI format, incremental SSE decoding, model-specific reasoning effort and isolated, in-memory continuity for multi-step tool calls.
* Inspect [the actual effort field and output cap](docs/effort.md) before sending, including when custom generation settings are present.
* Request and response adapters for GPT Image, Gemini Omni and Veo, Gemini Live, GPT-Live, ElevenLabs and Deepgram. The host supplies media capture, playback and transport.
* [Search the web](docs/web.md) with Exa, Tavily, Brave or DeepSeek. Read one approved HTTPS page with Exa, Tavily or DeepSeek. Tavily keyless access requires an explicit choice.
* Explicit retry and route decisions. Early delivery of complete tool calls is off by default.

## Build and test

Use CMake 3.19 or newer and a C++17 compiler. This example downloads the pinned nlohmann/json header during configuration. For an offline build, install nlohmann/json 3.11 or newer or replace the download option with `-DAIP_JSON_INCLUDE_DIR=/path/to/include`.

```sh
cmake -S . -B build -DAIP_FETCH_JSON=ON -DAIP_BUILD_TESTS=ON -DAIP_BUILD_EXAMPLE=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The [C example](examples/inspect.c) builds a request without sending it. Link `ai_providers::ai_providers` or compile the source directly as described in the [integration guide](docs/integration.md). The library makes no network calls. Your configured provider may charge for requests.

## Integration and maintenance

* [C ABI, tool history and streaming](docs/integration.md)
* [Media, speech, search and routing examples](docs/providers.md)
* [Validation scope and reproducible benchmarks](docs/validation.md)
* [Provider references and maintenance workflow](docs/maintenance.md)
* [Change log](CHANGELOG.md)

Treat complete requests and private provider state as confidential. Keep keys in protected storage, bind them to trusted origins, and exclude them from logs, diagnostics and sync.

Released under the [MIT License](LICENSE). See [third-party notices](THIRD_PARTY.md).
