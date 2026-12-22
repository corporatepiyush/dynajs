// covers: contract dyna:compress.tarPack dyna:compress.tarExtract -- damaged archives
import * as Z from "dyna:compress";
import { suite } from "../lib/kit.js";
import { archive } from "./codec_cases.js";

await archive(suite("compress-tar-archive-worst-case"), "tar", Z.tarPack, Z.tarExtract);
