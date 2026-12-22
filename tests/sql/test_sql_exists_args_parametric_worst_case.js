// covers: dyna:sql.exists
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-exists-args-worst-case"), M.exists, () => [M.select("a").from("t")]);
