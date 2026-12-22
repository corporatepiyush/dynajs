// covers: dyna:email.decodeWord
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:email";

await damaged(suite("email-decode-word-damage-worst-case"), (u) => M.decodeWord(u), "=?utf-8?B?w6nmvKI=?= x =?iso-8859-1?Q?=E9_a?=", { name: "decodeWord" });
