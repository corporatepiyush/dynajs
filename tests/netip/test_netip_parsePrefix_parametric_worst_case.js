// covers: contract dyna:netip.parsePrefix -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase } from "../lib/grammar.js";
import * as N from "dyna:netip";

const t = suite("netip-parsers-worst-case-parsePrefix");

// input grammars
const v4 = (r) => r.times(4, () => r.pick([String(r.int(300)), "0", "255", "256", "01", "0x1"])).join(".");
const v6 = (r) => { const g = r.times(r.bool(6) ? r.int(11) : 8, () => r.u32().toString(16).slice(0, 1 + r.int(5))); if (r.bool()) g.splice(r.int(g.length + 1), r.int(4), ""); return g.join(":") + r.pick(["", "", "%eth0", "::" + v4(r), ":" + v4(r)]); };
const addr = (r) => r.pick([v4(r), v6(r), "::", "::ffff:" + v4(r), "[::1]", "localhost", " 1.2.3.4"]);

parserCase(t, "netip.parsePrefix", "text", sanScale(10000, 1000), 1000, (r) => addr(r) + "/" + r.pick([String(r.int(140)), "-1", "", "08", "+1"]), (v) => N.parsePrefix(v));

await t.run();
