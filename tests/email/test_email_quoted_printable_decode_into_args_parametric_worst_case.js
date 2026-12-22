// covers: dyna:email.quotedPrintableDecodeInto
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:email";

await hostile(suite("email-quoted-printable-decode-into-args-worst-case"), M.quotedPrintableDecodeInto, () => ["a=20b=\r\n=3D", new Uint8Array(64), {}]);
