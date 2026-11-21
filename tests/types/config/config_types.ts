// tests/types/config: compile-time contract of src/modules/config/config.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { TOML, INI, Env, TomlTable, TomlValue, IniDocument } from "dyna:config";

const t: TomlTable = TOML.parse("a = 1", { bigint: true });
const v: TomlValue | undefined = t["a"];
if (typeof v === "bigint" || typeof v === "number") v.toString();
TOML.stringify({ a: 1, b: [1, 2], c: { d: "x" } });
// @ts-expect-error the TOML root must be an object
TOML.stringify("x");
// @ts-expect-error a TOML value is never a function
const bad: TomlValue = () => 1;
const ini: IniDocument = INI.parse("[s]\nk=v\nflag\n");
const sec = ini["s"];
if (typeof sec === "object" && !Array.isArray(sec)) { const k = sec["k"]; if (typeof k === "string") k.toUpperCase(); }
// @ts-expect-error INI values are strings, lists or true
const badIni: IniDocument = { n: 5 };
const env: Record<string, string> = Env.parse("A=1");
void bad; void badIni; void env;
