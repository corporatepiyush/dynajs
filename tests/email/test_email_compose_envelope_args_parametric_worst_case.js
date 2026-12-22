// covers: dyna:email.composeEnvelope
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:email";

const MSG = () => ({ from: "a@b.test", to: ["c@d.test"], subject: "s é", text: "body\n.\n", html: "<p>x</p>" });

await hostile(suite("email-compose-envelope-args-worst-case"), M.composeEnvelope, () => [MSG()]);
