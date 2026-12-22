// covers: dyna:email.formatAddress
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:email";

await hostile(suite("email-format-address-args-worst-case"), M.formatAddress, () => [{ name: "A, B", address: "a@b.test" }]);
