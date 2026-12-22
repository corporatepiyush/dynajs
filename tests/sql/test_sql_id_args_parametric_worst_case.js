// covers: dyna:sql.id
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-id-args-worst-case"), M.id, () => ["s", "t"]);
