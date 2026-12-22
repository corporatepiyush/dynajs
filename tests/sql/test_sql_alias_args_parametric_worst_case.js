// covers: dyna:sql.alias
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-alias-args-worst-case"), M.alias, () => ["a", "b"]);
