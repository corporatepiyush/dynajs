// covers: dyna:sql.insertInto
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-insert-into-args-worst-case"), M.insertInto, () => ["t"]);
