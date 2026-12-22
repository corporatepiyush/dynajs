// covers: dyna:dkim.verify
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:dkim";
import { ed25519Generate, ed25519PemFromRaw } from "dyna:crypto";

const MSG = "From: a@b.test\r\nTo: c@d.test\r\nSubject: s\r\nDate: Fri, 25 Dec 2026 10:00:00 +0000\r\n\r\nbody  line \r\n\r\n";
const KEYS = ed25519PemFromRaw(ed25519Generate());
const SIGN = () => ({ domain: "b.test", selector: "s1", privateKey: KEYS.privateKey, algorithm: "ed25519-sha256" });
const LOOKUP = { lookup: async () => ["v=DKIM1; k=ed25519; p=" + KEYS.publicKey.replace(/-----[^-]+-----|\s/g, "").slice(-44)] };
const SIGNED = async () => (await M.sign(MSG, SIGN())) + MSG;

await damaged(suite("dkim-verify-damage-worst-case"), (u) => M.verify(u, LOOKUP), await SIGNED(), { name: "verify" });
