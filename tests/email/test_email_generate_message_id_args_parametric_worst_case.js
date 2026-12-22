// covers: dyna:email.generateMessageId
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:email";

await hostile(suite("email-generate-message-id-args-worst-case"), M.generateMessageId, () => ["example.test"]);
