// covers: dyna:email.parseAddressList
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:email";

await damaged(suite("email-parse-address-list-damage-worst-case"), (u) => M.parseAddressList(u), "Group: a@b.test, \"q, r\" <c@d.test> (comment), =?utf-8?Q?x?= <e@[1.2.3.4]>;, f@g.test", { name: "parseAddressList" });
