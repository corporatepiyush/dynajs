// covers: dyna:email.quotedPrintableDecode
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:email";

await damaged(suite("email-quoted-printable-decode-damage-worst-case"), (u) => M.quotedPrintableDecode(u), "a=20b=\r\n=3D=C3=A9 end \t\r\n", { name: "quotedPrintableDecode" });
