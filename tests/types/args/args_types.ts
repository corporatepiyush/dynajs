// tests/types/args: compile-time contract of src/modules/args/args.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Command, ArgsError, CommandSpec, OptionSpec, ParseResult, EXIT_OK, EXIT_USAGE } from "dyna:args";

const opt: OptionSpec = { name: "num", short: "n", type: "int", min: 1, max: 9, env: "N", default: 3 };
const spec: CommandSpec = { name: "tool", options: [opt], positionals: [{ name: "file", variadic: true }], commands: [{ name: "sub" }] };
const c = new Command(spec);
const r: ParseResult = c.parse(["-n", "2"], { abbrev: true, env: { N: "1" }, config: { num: 2 } });
const action: "run" | "help" | "version" = r.action;
const cmd: string[] = r.command;
const dd: number = r.dashdash;
const text: string = c.help({ width: 40, command: ["sub"] });
const man: string = c.man({ date: "2026" });
const comp: string = c.completion("fish", { name: "tool" });
const nm: string = c.name;
const ver: string | undefined = c.version;
try { c.parse(); } catch (e) { if (e instanceof ArgsError) { const code: string = e.code; const x: 2 = e.exitCode; const s: string[] = e.suggestions; c.formatError(e, { width: 80 }); void [code, x, s]; } }
const ok0: 0 = EXIT_OK;
const ok2: 2 = EXIT_USAGE;
// @ts-expect-error unknown option type
const badType: OptionSpec = { name: "x", type: "number" };
// @ts-expect-error name is required
const noName: OptionSpec = { short: "x" };
// @ts-expect-error repeat is last or error
const badRepeat: OptionSpec = { name: "x", repeat: "first" };
// @ts-expect-error unknown spec key
const badSpec: CommandSpec = { name: "t", subcommands: [] };
// @ts-expect-error shell is bash, zsh or fish
c.completion("powershell");
// @ts-expect-error parse takes strings
c.parse([1]);
// @ts-expect-error a command is built from a spec object
new Command("t");
void [action, cmd, dd, text, man, comp, nm, ver, ok0, ok2, badType, noName, badRepeat, badSpec];
