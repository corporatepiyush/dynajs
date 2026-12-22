// covers: dyna:sql.unsafeRaw
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:sql";

await hostile(suite("sql-unsafe-raw-args-worst-case"), M.unsafeRaw, () => ["1"]);
