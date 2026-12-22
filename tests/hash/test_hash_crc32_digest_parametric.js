// covers: contract dyna:hash.crc32 -- against saved vectors
import * as H from "dyna:hash";
import { suite } from "../lib/kit.js";
import { checksum } from "./digest_cases.js";

await checksum(suite("hash-crc32-parametric"), "crc32", H.crc32);
