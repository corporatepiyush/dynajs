// covers: contract dyna:args.Command -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, CHAR, TEXT } from "../lib/grammar.js";
import { Command } from "dyna:args";

const t = suite("args-parsers-worst-case-Command");
const command = new Command({ name: "p", options: [{ name: "a", short: "a", type: "string" }, { name: "b", short: "b", type: "bool", negatable: true }, { name: "c", type: "int", min: 0, max: 9 }], positionals: [{ name: "rest", variadic: true }] });

parserCase(t, "args.Command.parse", "argv", sanScale(10000, 1000), 1000, (r) => r.times(r.int(8), () => r.pick(["--a", "--a=1", "--a=", "-a", "-abc", "-", "--", "--no-a", "1", "x", "", "--__proto__", "-" + CHAR(r), "--" + TEXT(r, 6), TEXT(r, 8)])), (v) => command.parse(v));

await t.run();
