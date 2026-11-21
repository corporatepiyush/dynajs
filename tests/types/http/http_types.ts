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
