// covers: dyna:email.formatAddressList
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:email";

await hostile(suite("email-format-address-list-args-worst-case"), M.formatAddressList, () => [["a@b.test", { address: "c@d.test" }]]);
