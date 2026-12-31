# AI Providers SDK

[English](README.en.md) · [简体中文](README.zh-CN.md) · [日本語](README.ja.md)

ローカル AI アプリ向けの C++17 ライブラリです。共通の会話形式を C API に渡すと、各社の仕様に合ったリクエストを組み立てます。アプリの通信層で送信し、応答を SDK に渡すと、テキスト、ツール呼び出し、使用量を取り出せます。ライブラリの実行にアカウントや常駐サービスは不要です。

[Responses のキャッシュ計測](docs/responses-cache.md)では、読み取り、保持時間別の書き込み、通常の入力を区別します。対象の OpenAI 公式モデルでは、クライアントが固定指示を先頭の開発者メッセージに配置できます。

[Messages の使用量](docs/providers.md#conflicting-usage-counters)では、互換フィールドが同時に返されても通常の入力、キャッシュの読み取りと書き込みを区別します。後から届いた標準フィールドの値がゼロの場合も反映します。

[DeepSeek 連携](docs/integration.md#deepseek-accounting-and-closure)では、キャッシュ情報が未報告の場合とヒット数ゼロを区別します。最後のリクエストでは、追加のツールを提示せずに取得済みの結果を利用できます。

OpenAI Responses のストリームが HTTP 200 で始まっても、[残高不足を検出](docs/providers.md)できます。ホストアプリは出力や操作の状況を確認し、設定済みの予備キーを使えるか判断します。

[ストリームの処理](docs/integration.md#length-delimited-input)では、JSON イベントと引数が揃っていることを確認してから、ツール呼び出しをアプリに渡します。

![アプリから SDK を通じて通信層にリクエストが渡され、検証済みの結果が戻ります。](docs/media/flow.ja.svg)

## 機能

* OpenAI Responses と Chat Completions、Anthropic Messages、DeepSeek、Gemini に対応します。互換ゲートウェイには API のベース URL と専用の認証情報を設定できます。
* MCP と OpenAI 形式のツール定義、SSE の逐次解析、モデル別の推論レベルを扱います。複数回のツール呼び出しに必要な状態は、タスクごとに分離したメモリ内に保持します。
* [実際の推論設定と出力上限](docs/effort.md)を確認し、既知の互換性の問題を送信前に検出できます。
* GPT Image、Gemini Omni と Veo、Gemini Live、GPT-Live、ElevenLabs、Deepgram のリクエストと応答を変換します。録音、再生、通信はアプリが担当します。
* Exa、Tavily、Brave、DeepSeek で[ウェブ検索](docs/web.md)ができます。Exa、Tavily、DeepSeek では、アクセスを許可した HTTPS ページを 1 件ずつ読み取れます。Tavily を API キーなしで利用するには、明示的に設定を有効にしてください。
* 再試行や経路切り替えの条件を指定できます。ストリームの途中で確定済みのツール呼び出しを受け取る機能は、初期設定では無効です。

## ビルドとテスト

CMake 3.19 以降と C++17 対応のコンパイラが必要です。次の例では設定時に指定バージョンの nlohmann/json ヘッダーを取得します。オフラインでビルドする場合は nlohmann/json 3.11 以降を事前にインストールするか、ダウンロード用オプションを `-DAIP_JSON_INCLUDE_DIR=/path/to/include` に置き換えてください。

```sh
cmake -S . -B build -DAIP_FETCH_JSON=ON -DAIP_BUILD_TESTS=ON -DAIP_BUILD_EXAMPLE=ON
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

[C のサンプル](examples/inspect.c)はリクエストの組み立てまでを行います。`ai_providers::ai_providers` をリンクするか、[組み込みガイド](docs/integration.md)に従ってソースを直接コンパイルしてください。ライブラリ自体は通信しません。アプリから各社の API に送信したリクエストには料金が発生する場合があります。

## 組み込みと保守

* [C API、ツール履歴とストリーム解析](docs/integration.md)
* [メディア、音声、検索と経路選択の例](docs/providers.md)
* [検証範囲とベンチマークの再現手順](docs/validation.md)
* [各社の公式資料と保守手順](docs/maintenance.md)
* [変更履歴](CHANGELOG.md)

リクエスト全体とプロバイダー固有の状態には機密情報が含まれます。鍵は保護された領域に保存し、信頼する接続先に限定して使ってください。ログ、診断情報、同期対象には含めないでください。

[MIT ライセンス](LICENSE)で公開しています。[サードパーティに関する表記](THIRD_PARTY.md)もご確認ください。
