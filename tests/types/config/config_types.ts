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
import type { IniRecord } from "dyna:config";
const ir: IniRecord = { a: 1, b: "x", c: true, s: { k: "v", n: 2 } };
INI.stringify(ir);
// @ts-expect-error an INI scalar is never null (TypeError)
INI.stringify({ a: null });
// @ts-expect-error an INI value is never an array (TypeError)
INI.stringify({ a: [1] });
// @ts-expect-error INI nests one level only (TypeError)
INI.stringify({ s: { k: { z: 1 } } });
// @ts-expect-error an INI value is never a BigInt (TypeError)
INI.stringify({ a: 1n });
// @ts-expect-error the INI record is an object (TypeError)
INI.stringify("x");
// @ts-expect-error TOML has no null (TypeError)
TOML.stringify({ a: null });
// @ts-expect-error TOML has no undefined (TypeError)
TOML.stringify({ a: undefined });
// @ts-expect-error a Symbol is not a TOML value (TypeError)
TOML.stringify({ a: Symbol("s") });
TOML.stringify({ big: 1n, arr: [{ x: 1 }, { x: 2 }], nested: { n: [[1], [2]] } });
// @ts-expect-error the TOML root is an object, never an array (TypeError)
TOML.stringify([1]);
Env.stringify({ A: "1" });
// @ts-expect-error .env values must be strings (TypeError)
Env.stringify({ A: 1 });
