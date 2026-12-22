// tests/types/llm: compile-time contract of src/modules/llm/llm.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Anthropic, OpenAI, APIError, APIErrorType, ListPage, MessageBatch, ModelInfo, ChatUsage, EmbeddingResponse, RequestOptions, OpenAIRequestOptions } from "dyna:llm";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

async function main() {
    const a = new Anthropic({ apiKey: "k", baseURL: "https://x", apiVersion: "2023-06-01", maxRetries: 2, timeout: 1000, betas: ["b"], ca: "/ca.pem" });
    const o = new OpenAI({ apiKey: "k", organization: "org", project: "p", headers: { x: "1" } });
    // @ts-expect-error authToken is Anthropic-only
    new OpenAI({ authToken: "t" });
    // @ts-expect-error betas is Anthropic-only
    new OpenAI({ betas: [] });
    // @ts-expect-error maxRetries is a number
    new Anthropic({ maxRetries: "2" });

    const msg = await a.messages.create({ model: "m", max_tokens: 10, messages: [] }, { betas: ["x"], signal: null });
    assert<Eq<typeof msg.stop_reason, "end_turn" | "max_tokens" | "stop_sequence" | "tool_use" | "pause_turn" | "refusal" | null>>();
    msg.usage.input_tokens.toFixed();
    // @ts-expect-error max_tokens is required
    a.messages.create({ model: "m", messages: [] });
    const page = await a.messages.batches.list({ limit: 5 });
    assert<Eq<typeof page, ListPage<MessageBatch>>>();
    const models = await a.models.list();
    assert<Eq<typeof models.data, ModelInfo[]>>();
    models.data[0].id.toUpperCase();
    const f = await a.files.upload({ data: new Uint8Array(1), filename: "a.txt", mimeType: "text/plain", expiresInSeconds: 3600 });
    f.size_bytes.toFixed();
    // @ts-expect-error filename is required
    a.files.upload({ data: "x" });

    const opts: OpenAIRequestOptions = { timeout: 5, maxRetries: 1, signal: null };
    // @ts-expect-error OpenAI request options take no betas
    const bad: OpenAIRequestOptions = { betas: [] };
    const ro: RequestOptions = { ...opts, betas: ["b"] };
    const cc = await o.chat.completions.create({ model: "m", messages: [] }, opts);
    const u: ChatUsage | null = cc.usage;
    const e: EmbeddingResponse = await o.embeddings.create({ model: "m", input: ["a"], encoding_format: "base64" });
    // @ts-expect-error encoding_format is "float" | "base64"
    o.embeddings.create({ model: "m", input: "a", encoding_format: "hex" });
    for await (const ch of o.chat.completions.stream({ model: "m", messages: [] })) {
        for (const choice of ch.choices) {
            const d = choice.delta;
            assert<Eq<typeof d.content, string | null | undefined>>();
            assert<Eq<typeof d.refusal, string | null | undefined>>();
            const args: string | undefined = d.tool_calls?.[0]?.function?.arguments;
            const idx: number | undefined = d.tool_calls?.[0]?.index;
            assert<Eq<typeof d["audio"], unknown>>();
            void [args, idx];
        }
    }

    try { await a.messages.create({ model: "m", max_tokens: 1, messages: [] }); } catch (err) {
        if (err instanceof APIError) {
            const t: APIErrorType = err.type;
            const known: APIErrorType = "overloaded_error";
            const custom: APIErrorType = "server_error";
            err.status.toFixed(); err.retryable === true;
        }
    }
    void ro; void u; void e; void bad;
}
void main;
