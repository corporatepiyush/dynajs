// covers: contract dyna:hash.adler32 -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { checksum } from "./digest_cases.js";

await checksum(suite("hash-adler32-parametric"), "adler32", H.adler32);
