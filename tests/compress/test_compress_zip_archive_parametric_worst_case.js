// covers: contract dyna:compress.zipPack dyna:compress.zipExtractAll -- damaged archives
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { archive } from "./codec_cases.js";

await archive(suite("compress-zip-archive-worst-case"), "zip", Z.zipPack, Z.zipExtractAll);
