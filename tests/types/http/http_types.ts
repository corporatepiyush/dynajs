// tests/types/http: compile-time contract of src/modules/http/http.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Path } from "dyna:file";
import { App, AppOptions, AppHandler, HTTPServer, HTTPServerAsync, WsHandlers, ByteRange, RangeParse, MultipartFormat, MultipartPart, MultipartParse } from "dyna:http";

const ao: AppOptions = { port: 0, compress: false, backlog: 128, workers: 1 };
const h: AppHandler = (req) => ({ status: 200, body: req.path });
const ws: WsHandlers = { upgrade: (r) => r.origin === "https://a", message: (s, d) => s.send(d) };
new App(ao).get("/a/:id", h).ws("/ws", ws).static("/s", new Path("/srv"), { maxFileSize: 1 << 20, allow: [".html"] });
new HTTPServer({ port: 0, workers: 2, requestTimeoutMs: 1000, routes: { "/": "ok" } });
new HTTPServerAsync({ idleTimeoutMs: 5, maxConns: 0 });
const r = RangeParse("bytes=0-1", 10);
if (Array.isArray(r)) { const b: ByteRange = r[0]; void b.end; }
const mf = MultipartFormat([{ name: "a", value: "x" }]);
const parts: MultipartPart[] = MultipartParse(mf.contentType, mf.body);
// @ts-expect-error requestTimeoutMs belongs to HTTPServer, not HTTPServerAsync
new HTTPServerAsync({ requestTimeoutMs: 5 });
// @ts-expect-error a static root must be a Path (TypeError for a string)
new App().static("/s", "/srv");
// @ts-expect-error App options are strict
new App({ portt: 1 });
void parts;
import { App as AppU } from "dyna:http";
const au = new AppU({ port: 0 });
au.upload("/up", { dir: new Path("/x"), maxFileSize: 1024, allow: ["text/plain"] }, (saved, meta) => ({ ok: 1, saved, size: meta.size, tags: ["a"] }));
au.upload("/up2", {}, () => {});
au.upload("/up3", {}, () => [1, 2]);
au.upload("/up4", {}, () => undefined);
type UploadHandler = Parameters<AppU["upload"]>[2];
type EqU<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assertU<T extends true>(): void;
assertU<EqU<ReturnType<UploadHandler>, JSONObject | JSONValue[] | void | Promise<JSONObject | JSONValue[] | void>>>();

declare const streamApp: import("dyna:http").App;
streamApp.post("/s", async (req) => { await req.body.getReader().read(); return "ok"; }, { streamBody: true, maxBodyBytes: 1024 });
streamApp.get("/s", (req) => req.body.length, {});
// @ts-expect-error: without streamBody the body is a string
streamApp.put("/s", (req) => req.body.getReader(), { streamBody: false });
// @ts-expect-error: maxBodyBytes is a number
streamApp.del("/s", () => "ok", { maxBodyBytes: "1" });
