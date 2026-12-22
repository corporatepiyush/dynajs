// covers: dyna:email.parseStream
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:email";

const RAW = () => new TextEncoder().encode("From: A B <a@b.test>\r\nTo: \"c, d\" <c@d.test>, e@f.test\r\nSubject: =?utf-8?B?w6nmvKI=?= =?iso-8859-1?Q?=E9?=\r\nDate: Fri, 25 Dec 2026 10:00:00 +0100\r\nMIME-Version: 1.0\r\nContent-Type: multipart/mixed; boundary=\"b1\"\r\n\r\n--b1\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: quoted-printable\r\n\r\nhi=20there=\r\n!\r\n--b1\r\nContent-Type: application/octet-stream\r\nContent-Disposition: attachment; filename*=utf-8\'\'%e2%82%ac.bin\r\nContent-Transfer-Encoding: base64\r\n\r\nAAECAwQF\r\n--b1--\r\n");

await damaged(suite("email-parse-stream-damage-worst-case"), async (u) => { for await (const p of M.parseStream(new ReadableStream({ start(c) { c.enqueue(typeof u === "string" ? new TextEncoder().encode(u) : u); c.close(); } }))) { if (p.body) await p.body.drain?.(); else await p.drain?.(); } }, RAW(), { name: "parseStream" });
