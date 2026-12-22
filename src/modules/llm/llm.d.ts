/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:llm
/** dyna:llm — Claude Messages and OpenAI Chat Completions clients over the dyna:http transport; network I/O runs off the JS thread and every call is async.
 *  The module never picks a model; bodies are sent as given (JSON.stringify), so API-version rules (e.g. a 400 for temperature on 2026-10-21) surface as APIError. */
declare module "dyna:llm" {
    /** A content block as the API returns it (text, thinking, redacted_thinking, tool_use, server_tool_use, server tool results, ...); unknown types pass through. */
    interface ContentBlock {
        type: string;
        text?: string;
        thinking?: string;
        signature?: string;
        id?: string;
        name?: string;
        input?: JSONObject;
        citations?: unknown[];
        /** Non-enumerable; set when a streamed tool_use input is not a JSON object (eager_input_streaming): `input` is then {} and `raw` the text received.
         *  Answer with tool_result {is_error: true, content: JSON.stringify({INVALID_JSON: raw})} instead of running the tool. */
        readonly inputError?: { raw: string; message: string };
        [key: string]: unknown;
    }
    /** stop_details is set only for "refusal"; stop_reason is null while streaming. Never run tool calls on "max_tokens" or "refusal": the input can be cut off. */
    interface Message {
        id: string;
        type: "message";
        role: "assistant";
        model: string;
        content: ContentBlock[];
        stop_reason: "end_turn" | "max_tokens" | "stop_sequence" | "tool_use" | "pause_turn" | "refusal" | null;
        stop_sequence: string | null;
        stop_details?: { type: "refusal"; category: string | null; explanation?: string } | null;
        usage: MessageUsage;
        [key: string]: unknown;
    }
    interface MessageUsage {
        input_tokens: number;
        output_tokens: number;
        cache_creation_input_tokens?: number;
        cache_read_input_tokens?: number;
        [key: string]: unknown;
    }
    /** One streamed event as sent (message_start, content_block_start/delta/stop, message_delta, message_stop, ping, and any type added later). */
    interface StreamEvent {
        type: string;
        [key: string]: unknown;
    }
    /** Anthropic per-request options, merged over the client's (headers appended after its own); betas join its anthropic-beta list. */
    interface RequestOptions {
        headers?: HeaderMap;
        /** Socket inactivity limit, ms 1..86400000; a stream that keeps delivering events never hits it. */
        timeout?: number;
        /** 0..10. */
        maxRetries?: number;
        /** Abort rejects APIError {status 0, type "aborted", retryable false} and shuts the socket at once (a TCP connect: when it ends); a settled call is unaffected.
         *  The listener is removed when the call settles; a value without boolean `aborted` and addEventListener is a TypeError; null means none. */
        signal?: AbortSignal | null;
        betas?: string[];
    }
    /** OpenAI per-request options, merged over the client's (headers appended after its own); a betas key is a TypeError. */
    interface OpenAIRequestOptions {
        headers?: HeaderMap;
        /** Socket inactivity limit, ms 1..86400000; a stream that keeps delivering events never hits it. */
        timeout?: number;
        /** 0..10. */
        maxRetries?: number;
        /** Abort rejects APIError {status 0, type "aborted", retryable false} and shuts the socket at once (a TCP connect: when it ends); a settled call is unaffected.
         *  The listener is removed when the call settles; a value without boolean `aborted` and addEventListener is a TypeError; null means none. */
        signal?: AbortSignal | null;
    }
    /** Anthropic client options; an unknown key is a TypeError naming the valid ones. */
    interface AnthropicOptions {
        /** 0..10, default 2. */
        maxRetries?: number;
        /** Socket inactivity limit, ms 1..86400000, default 600000. */
        timeout?: number;
        /** Sent on every request. */
        headers?: HeaderMap;
        /** CA bundle path or inline PEM; replaces the platform trust store for https. */
        ca?: string;
        /** Sent as x-api-key; default ANTHROPIC_API_KEY. A request with neither key nor token rejects with TypeError. */
        apiKey?: string;
        /** Sent as Authorization: Bearer; default ANTHROPIC_AUTH_TOKEN. */
        authToken?: string;
        /** Default ANTHROPIC_BASE_URL, then https://api.anthropic.com; a trailing / is dropped; a query is a TypeError. */
        baseURL?: string;
        /** The anthropic-version header, default "2026-10-21" ("2023-06-01" pins the older contract). */
        apiVersion?: string;
        /** Joined into anthropic-beta. */
        betas?: string[];
    }
    /** OpenAI client options; an unknown key is a TypeError naming the valid ones. */
    interface OpenAIOptions {
        /** 0..10, default 2. */
        maxRetries?: number;
        /** Socket inactivity limit, ms 1..86400000, default 600000. */
        timeout?: number;
        /** Sent on every request. */
        headers?: HeaderMap;
        /** CA bundle path or inline PEM; replaces the platform trust store for https. */
        ca?: string;
        /** Sent as Authorization: Bearer; default OPENAI_API_KEY. Empty/null on loopback or allowNoAuth omits the header. */
        apiKey?: string | null;
        /** API root with its version path: default OPENAI_BASE_URL, then https://api.openai.com/v1; a trailing / is dropped; a query is a TypeError. */
        baseURL?: string;
        /** OpenAI-Organization header; default OPENAI_ORG_ID. */
        organization?: string;
        /** OpenAI-Project header; default OPENAI_PROJECT_ID. */
        project?: string;
        /** Allow requests without credentials (omits Authorization header; for local OpenAI-compatible servers). */
        allowNoAuth?: boolean;
    }
    /** The POST /v1/messages body; system, tools, thinking, metadata, ... pass through unchanged. */
    interface MessageCreateParams {
        model: string;
        max_tokens: number;
        messages: unknown[];
        [key: string]: unknown;
    }
    /** A cursor page (GET list endpoints). */
    interface ListPage<T> {
        data: T[];
        has_more: boolean;
        first_id: string | null;
        last_id: string | null;
    }
    /** A model object as the server returns it. */
    interface ModelInfo {
        id: string;
        [key: string]: unknown;
    }
    /** Anthropic Messages API client. Retries 408, 409, 429, >= 500 and connection failures up to maxRetries, honouring retry-after(-ms) up to 60 s, else backoff
     *  from 500 ms doubling to 8 s (+-25% jitter). A stream is retried only until its response head arrives, never replayed after. */
    class Anthropic implements DynResource {
        constructor(opts?: AnthropicOptions);
        readonly baseURL: string;
        readonly apiVersion: string;
        readonly maxRetries: number;
        readonly timeout: number;
        readonly messages: {
            /** POST /v1/messages. TypeError when model (no default), max_tokens or messages is missing, or stream is true (use stream()). */
            create(body: MessageCreateParams, opts?: RequestOptions): Promise<Message>;
            /** POST /v1/messages with stream: true, sent on the first next()/finalMessage()/finalText(); the body's own `stream` key is ignored. */
            stream(body: MessageCreateParams, opts?: RequestOptions): MessageStream;
            /** POST /v1/messages/count_tokens; max_tokens is not required. */
            countTokens(body: { model: string; messages: unknown[]; [key: string]: unknown }, opts?: RequestOptions): Promise<{ input_tokens: number; [key: string]: unknown }>;
            /** Message Batches API (no beta header): at most 100000 requests or 256 MB per batch; params must not set stream. */
            readonly batches: {
                /** RangeError unless 1..100000 requests; TypeError (naming the index) for an entry without a non-empty custom_id or object params; both before I/O. */
                create(body: { requests: Array<{ custom_id: string; params: MessageCreateParams }> }, opts?: RequestOptions): Promise<MessageBatch>;
                /** The id is one percent-encoded path segment (empty or non-string: TypeError). */
                retrieve(id: string, opts?: RequestOptions): Promise<MessageBatch>;
                /** Newest first. */
                list(query?: { limit?: number; after_id?: string; before_id?: string }, opts?: RequestOptions): Promise<ListPage<MessageBatch>>;
                /** processing_status becomes "canceling", then "ended". */
                cancel(id: string, opts?: RequestOptions): Promise<MessageBatch>;
                /** An in-progress batch must be canceled first (the API answers 400). */
                delete(id: string, opts?: RequestOptions): Promise<{ id: string; type: "message_batch_deleted" }>;
                /** Connected on the first next(); results arrive in any order (match by custom_id). A bad id throws TypeError synchronously. */
                results(id: string, opts?: RequestOptions): BatchResults;
            };
        };
        /** Files API (GA: no beta header; files-api-2025-04-14 only for legacy shapes). Reference a file as {type: "document" | "image", source: {type: "file", file_id}}. */
        readonly files: {
            /** Multipart: one "file" part plus expires_in_seconds; data sent byte for byte (strings UTF-8). Before I/O: filename 1..255 chars without < > : " | ? * \ /
             *  or 0x00-0x1F, mimeType non-empty header-safe (TypeError), expiresInSeconds integer (TypeError) in 3600..7776000 (RangeError). Server cap 500 MB (413). */
            upload(file: AIFileUpload, opts?: RequestOptions): Promise<FileObject>;
            /** limit (default 20, max 1000) and page (the previous next_page) page through; ids (max 100, else RangeError; not with page/limit) is sent as ids[]. */
            list(query?: { limit?: number; page?: string; ids?: string[] }, opts?: RequestOptions): Promise<{ data: FileObject[]; next_page: string | null; [key: string]: unknown }>;
            retrieveMetadata(id: string, opts?: RequestOptions): Promise<FileObject>;
            /** At most 512 MiB; only API-created files (downloadable: true): an uploaded file answers 400, an expired one 404 (APIError). */
            download(id: string, opts?: RequestOptions): Promise<Uint8Array>;
            delete(id: string, opts?: RequestOptions): Promise<{ id: string; type: "file_deleted" }>;
        };
        readonly models: {
            list(query?: { limit?: number; after_id?: string; before_id?: string }, opts?: RequestOptions): Promise<ListPage<ModelInfo>>;
            /** The id is percent-encoded. */
            retrieve(id: string, opts?: RequestOptions): Promise<ModelInfo>;
        };
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** files.upload input; an unknown key is a TypeError. */
    interface AIFileUpload {
        data: BufferSource | string;
        filename: string;
        /** Sent as the part's Content-Type only when given. */
        mimeType?: string;
        expiresInSeconds?: number;
    }
    /** Async iterator of StreamEvent plus the accumulated Message; thinking blocks keep their signature; a tool_use input is parsed at its content_block_stop.
     *  One read at a time (TypeError); `event: error` rejects with its APIError; an early end or non-object data rejects status 0 "connection_error"/"stream_error". */
    class MessageStream implements DynResource, AsyncIterableIterator<StreamEvent> {
        /** Not constructible: use client.messages.stream(body). */
        private constructor();
        next(): Promise<IteratorResult<StreamEvent, undefined>>;
        /** Closes the connection (a for-await break calls it). */
        return(): Promise<IteratorResult<StreamEvent, undefined>>;
        [Symbol.asyncIterator](): MessageStream;
        /** Reads to message_stop and resolves the Message. */
        finalMessage(): Promise<Message>;
        /** finalMessage() with its text blocks concatenated. */
        finalText(): Promise<string>;
        /** The Message so far (text and thinking up to the last delta), or null before message_start. */
        readonly message: Message | null;
        /** The response status once connected, else null. */
        readonly status: number | null;
        /** The request-id response header once connected, else null. */
        readonly requestId: string | null;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** request_counts sum to the batch size; results_url is set once processing_status is "ended". */
    interface MessageBatch {
        id: string;
        type: "message_batch";
        processing_status: "in_progress" | "canceling" | "ended";
        request_counts: { processing: number; succeeded: number; errored: number; canceled: number; expired: number };
        ended_at: string | null;
        created_at: string;
        expires_at: string;
        cancel_initiated_at: string | null;
        results_url: string | null;
        [key: string]: unknown;
    }
    /** One results line: succeeded carries the Message, errored the API error object. */
    interface BatchResult {
        custom_id: string;
        result: { type: "succeeded"; message: Message } | { type: "errored"; error: { type: "error"; error: { type: string; message: string } } }
            | { type: "canceled" } | { type: "expired" };
    }
    /** downloadable is true only for API-produced files (e.g. code execution); expires_at is null when it never expires. */
    interface FileObject {
        id: string;
        type: "file";
        filename: string;
        mime_type: string;
        size_bytes: number;
        created_at: string;
        downloadable: boolean;
        expires_at?: string | null;
        [key: string]: unknown;
    }
    /** Batch JSONL results, one parsed line per next() (a line is capped at 64 MiB; CRLF, blank and unterminated last lines accepted); one read at a time.
     *  Non-object line: APIError "stream_error"; read failure or short body: "connection_error"; non-2xx rejects the first next(). Never a partial line. */
    class BatchResults implements DynResource, AsyncIterableIterator<BatchResult> {
        /** Not constructible: use client.messages.batches.results(id). */
        private constructor();
        next(): Promise<IteratorResult<BatchResult, undefined>>;
        /** Closes the connection (a for-await break calls it). */
        return(): Promise<IteratorResult<BatchResult, undefined>>;
        [Symbol.asyncIterator](): BatchResults;
        /** The response status once connected, else null. */
        readonly status: number | null;
        /** The request-id response header once connected, else null. */
        readonly requestId: string | null;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** The stream accumulator on its own: feed raw SSE bytes in any split (a recorded stream, a proxy) and read the Message. */
    class MessageAccumulator {
        constructor();
        /** Feeds bytes (UTF-8 string or Uint8Array) and returns the events completed by them, in order; throws what MessageStream would reject with. */
        feed(chunk: ByteSource | string): StreamEvent[];
        /** The Message so far, or null before message_start. */
        readonly message: Message | null;
        /** True once message_stop was fed. */
        readonly done: boolean;
    }
    /** content is null for a tool-call-only turn or refusal; reasoning (ollama, llama.cpp) / reasoning_content (vLLM, DeepSeek) appear only when sent.
     *  tool_calls arguments are the model's unparsed JSON text: parse it and answer a failure with a tool message. Unknown keys pass through. */
    interface ChatCompletionMessage {
        role: "assistant";
        content: string | null;
        refusal: string | null;
        reasoning?: string;
        reasoning_content?: string;
        tool_calls?: Array<{ id: string; type: "function"; function: { name: string; arguments: string } }>;
        [key: string]: unknown;
    }
    interface ChatUsage {
        prompt_tokens: number;
        completion_tokens: number;
        total_tokens: number;
        [key: string]: unknown;
    }
    /** finish_reason "length" means max tokens hit (tool call arguments may be cut off: do not run them); null while streaming. usage is null when a stream did not ask. */
    interface ChatCompletion {
        id: string;
        object: "chat.completion";
        created: number;
        model: string;
        choices: Array<{ index: number; message: ChatCompletionMessage; finish_reason: "stop" | "length" | "tool_calls" | "content_filter" | null;
            logprobs: { content?: unknown[]; refusal?: unknown[] } | null; [key: string]: unknown }>;
        usage: ChatUsage | null;
        [key: string]: unknown;
    }
    /** A key is present only when the server sent it; tool_calls entries carry index and partial fields (arguments is a text fragment). */
    interface ChatCompletionDelta {
        role?: string;
        content?: string | null;
        refusal?: string | null;
        reasoning?: string;
        reasoning_content?: string;
        tool_calls?: Array<{ index: number; id?: string; type?: "function"; function?: { name?: string; arguments?: string } }>;
        [key: string]: unknown;
    }
    /** One streamed chunk as sent; the final usage chunk has choices: []. */
    interface ChatCompletionChunk {
        id: string;
        object: "chat.completion.chunk";
        created: number;
        model: string;
        choices: Array<{ index: number; delta: ChatCompletionDelta; finish_reason: string | null; [key: string]: unknown }>;
        usage?: ChatUsage | null;
        [key: string]: unknown;
    }
    /** The POST /chat/completions body; tools, response_format, max_completion_tokens, ... pass through unchanged (the server decides). */
    interface ChatCompletionCreateParams {
        model: string;
        messages: unknown[];
        [key: string]: unknown;
    }
    /** The embeddings body; dimensions, user, ... pass through. Without encoding_format "base64" is sent and every embedding resolves as a Float32Array. */
    interface EmbeddingCreateParams {
        model: string;
        input: string | string[] | number[] | number[][];
        /** Given explicitly, it is sent as is and the response is returned untouched. */
        encoding_format?: "float" | "base64";
        dimensions?: number;
        [key: string]: unknown;
    }
    interface EmbeddingResponse {
        object: "list";
        model: string;
        data: Array<{ object: "embedding"; index: number; embedding: Float32Array | number[] | string }>;
        usage: { prompt_tokens: number; total_tokens: number };
        [key: string]: unknown;
    }
    /** Client for OpenAI Chat Completions and compatible servers (ollama, llama-server, vLLM, LM Studio); transport, retry and error rules as Anthropic. */
    class OpenAI implements DynResource {
        constructor(opts?: OpenAIOptions);
        readonly baseURL: string;
        readonly maxRetries: number;
        readonly timeout: number;
        readonly chat: {
            readonly completions: {
                /** TypeError when model (no default) is missing or empty, messages is not an array, or stream is true (use stream()); body.error.code/param on APIError.body. */
                create(body: ChatCompletionCreateParams, opts?: OpenAIRequestOptions): Promise<ChatCompletion>;
                /** Sent on the first next()/finalChatCompletion()/finalContent(); the body's `stream` is ignored; stream_options {include_usage: true} is added unless given. */
                stream(body: ChatCompletionCreateParams, opts?: OpenAIRequestOptions): ChatCompletionStream;
            };
        };
        readonly models: {
            list(query?: Record<string, string | number | boolean>, opts?: OpenAIRequestOptions): Promise<{ object?: "list"; data: ModelInfo[]; [key: string]: unknown }>;
            /** The id is one percent-encoded path segment (empty or non-string: TypeError). */
            retrieve(id: string, opts?: OpenAIRequestOptions): Promise<ModelInfo>;
        };
        readonly embeddings: {
            /** model and input required (TypeError). Base64 decodes bit-exact little-endian float32; number arrays round to float32. A missing data array or bad
             *  embedding (bad base64, length not a multiple of 4, non-number, other type) rejects APIError "api_error" naming data[i]. */
            create(body: EmbeddingCreateParams, opts?: OpenAIRequestOptions): Promise<EmbeddingResponse>;
        };
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** Async iterator of chunks plus the accumulated ChatCompletion (tool calls keyed by index, arguments and logprobs concatenated). Only `data: [DONE]` ends cleanly:
     *  an early end rejects "connection_error"; an {error} line rejects with it; non-object data or an index outside 0..1023: "stream_error". One read at a time. */
    class ChatCompletionStream implements DynResource, AsyncIterableIterator<ChatCompletionChunk> {
        /** Not constructible: use client.chat.completions.stream(body). */
        private constructor();
        next(): Promise<IteratorResult<ChatCompletionChunk, undefined>>;
        /** Closes the connection (a for-await break calls it). */
        return(): Promise<IteratorResult<ChatCompletionChunk, undefined>>;
        [Symbol.asyncIterator](): ChatCompletionStream;
        /** Reads to [DONE] and resolves the ChatCompletion. */
        finalChatCompletion(): Promise<ChatCompletion>;
        /** finalChatCompletion().choices[0].message.content (null when that choice has no content). */
        finalContent(): Promise<string | null>;
        /** So far (null before the first chunk): tool calls keyed by index (else position), id/type/name from their first piece; other delta keys copied;
         *  usage from the choices-less final chunk; an end before [DONE] rejects even after every finish_reason. */
        readonly completion: ChatCompletion | null;
        /** The response status once connected, else null. */
        readonly status: number | null;
        /** The x-request-id (or request-id) response header once connected, else null. */
        readonly requestId: string | null;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** The Chat Completions stream accumulator on its own: feed raw SSE bytes in any split and read the ChatCompletion. */
    class ChatCompletionAccumulator {
        constructor();
        /** Returns the chunks completed by these bytes, in order (never [DONE]; bytes after it are ignored); throws what ChatCompletionStream would reject with. */
        feed(chunk: ByteSource | string): ChatCompletionChunk[];
        /** The ChatCompletion so far, or null before the first chunk. */
        readonly completion: ChatCompletion | null;
        /** True once data: [DONE] was fed. */
        readonly done: boolean;
    }
    /** Anthropic error.type by status: 400 invalid_request_error, 401 authentication_error, 402 billing_error, 403 permission_error, 404 not_found_error,
     *  413 request_too_large, 429 rate_limit_error, 500 api_error, 529 overloaded_error; the transport kinds; or an OpenAI-compatible server's type as sent. */
    type APIErrorType = "invalid_request_error" | "authentication_error" | "billing_error" | "permission_error" | "not_found_error" | "request_too_large"
        | "rate_limit_error" | "api_error" | "overloaded_error" | "connection_error" | "stream_error" | "aborted" | (string & {});
    interface APIErrorInit {
        status?: number;
        type?: string;
        requestId?: string;
        retryAfterMs?: number;
        headers?: HeaderMap;
        body?: unknown;
    }
    /** Every dyna:llm failure that is not a caller error (those are TypeError/RangeError). */
    class APIError extends Error {
        constructor(message?: string, init?: APIErrorInit);
        /** The HTTP status, or 0 for a transport or stream failure (also an OpenAI mid-stream error object). */
        readonly status: number;
        /** The body's error.type (see APIErrorType), else "connection_error", "stream_error" or "aborted" (the request's signal fired). */
        readonly type: APIErrorType;
        /** The body's request_id, else the request-id header, else x-request-id. */
        readonly requestId: string | null;
        /** From retry-after-ms / retry-after, else null. */
        readonly retryAfterMs: number | null;
        /** True for 408, 409, 429, >= 500 and connection errors. */
        readonly retryable: boolean;
        /** The response headers. */
        readonly headers: HeaderMap | null;
        /** The parsed error body. */
        readonly body: unknown;
    }
    /** MCPServer constructor options; unknown keys throw TypeError. */
    interface MCPServerOptions {
        name: string;
        version: string;
        instructions?: string;
    }
    /** MCP tool definition registered on MCPServer. */
    interface MCPToolSpec {
        description?: string;
        inputSchema: JSONObject;
        handler: (args: JSONObject) => unknown | Promise<unknown>;
    }
    /** MCP resource definition registered on MCPServer. */
    interface MCPResourceSpec {
        name?: string;
        description?: string;
        mimeType?: string;
        read: () => string | Uint8Array | Promise<string | Uint8Array>;
    }
    /** MCP prompt argument descriptor. */
    interface MCPPromptArgument {
        name: string;
        description?: string;
        required?: boolean;
    }
    /** MCP prompt definition registered on MCPServer. */
    interface MCPPromptSpec {
        description?: string;
        arguments?: MCPPromptArgument[];
        get: (args: Record<string, string>) => unknown | Promise<unknown>;
    }
    /** MCP tool metadata returned by listTools(). */
    interface MCPToolInfo {
        name: string;
        description?: string;
        inputSchema: JSONObject;
    }
    /** MCP tool call result returned by callTool(). */
    interface MCPToolResult {
        content: Array<{ type: string; text?: string; [key: string]: unknown }>;
        isError?: boolean;
        [key: string]: unknown;
    }
    /** MCP resource metadata returned by listResources(). */
    interface MCPResourceInfo {
        uri: string;
        name: string;
        description?: string;
        mimeType?: string;
    }
    /** MCP resource content returned by readResource(). */
    interface MCPResourceContent {
        uri: string;
        mimeType?: string;
        text?: string;
        blob?: string;
    }
    /** MCP prompt metadata returned by listPrompts(). */
    interface MCPPromptInfo {
        name: string;
        description?: string;
        arguments?: MCPPromptArgument[];
    }
    /** MCP prompt result returned by getPrompt(). */
    interface MCPPromptResult {
        description?: string;
        messages: Array<{ role: string; content: { type: string; text?: string; [key: string]: unknown } }>;
        [key: string]: unknown;
    }
    /** MCP initialize handshake result returned by MCPClient.connect(). */
    interface MCPInitializeResult {
        protocolVersion: string;
        serverInfo: { name: string; version: string };
        capabilities: JSONObject;
        instructions?: string;
    }
    /** Stdio child-process transport for MCPClient. */
    interface MCPStdioTransport {
        command: string;
        args?: string[];
        env?: Record<string, string>;
        cwd?: string;
    }
    /** HTTP JSON-RPC transport for MCPClient. */
    interface MCPHttpTransport {
        url: string;
        headers?: HeaderMap;
    }
    /** MCPClient options; unknown keys throw TypeError. */
    interface MCPClientOptions {
        name?: string;
        version?: string;
        timeoutMs?: number;
    }
    /** Native MCP (Model Context Protocol, JSON-RPC 2.0) server supporting tools, resources, prompts and stdio framing. */
    class MCPServer implements Disposable {
        constructor(options: MCPServerOptions);
        tool(name: string, spec: MCPToolSpec): this;
        resource(uri: string, spec: MCPResourceSpec): this;
        prompt(name: string, spec: MCPPromptSpec): this;
        /** Processes one JSON-RPC 2.0 line; returns serialized JSON response or null for notifications. */
        handleMessage(jsonLine: string): Promise<string | null>;
        /** Serves newline-delimited JSON-RPC 2.0 frames on stdin/stdout until EOF or close(). */
        serveStdio(): Promise<void>;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        [Symbol.dispose](): void;
    }
    /** Native MCP (Model Context Protocol, JSON-RPC 2.0) client supporting stdio child processes and HTTP endpoints. */
    class MCPClient implements AsyncDisposable, Disposable {
        constructor(transport: MCPStdioTransport | MCPHttpTransport, options?: MCPClientOptions);
        /** Performs initialize + notifications/initialized handshake. */
        connect(): Promise<MCPInitializeResult>;
        ping(): Promise<void>;
        listTools(options?: { cursor?: string }): Promise<MCPToolInfo[]>;
        callTool(name: string, args?: JSONObject): Promise<MCPToolResult>;
        listResources(options?: { cursor?: string }): Promise<MCPResourceInfo[]>;
        readResource(uri: string): Promise<MCPResourceContent>;
        listPrompts(options?: { cursor?: string }): Promise<MCPPromptInfo[]>;
        getPrompt(name: string, args?: Record<string, string>): Promise<MCPPromptResult>;
        close(): Promise<void>;
        dispose(): void;
        readonly closed: boolean;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
