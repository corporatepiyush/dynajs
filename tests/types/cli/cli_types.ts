// tests/types/cli: compile-time contract of src/modules/cli/cli.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Command, CommandOptionSpec } from "dyna:cli";

const spec: CommandOptionSpec = { type: "number", required: false, default: 3, env: "N" };
const c = new Command("tool").describe("d").option("-n, --num <n>", "count", spec).argument("file");
// @ts-expect-error option type is boolean | string | number
c.option("-x", "", { type: "int" });
// @ts-expect-error unknown option-spec key
const bad: CommandOptionSpec = { short: "x" };
const r = c.parse<{ options: { num: number }; arguments: string[]; command: string | null }>(["-n", "2"]);
r.options.num.toFixed();
void bad;
