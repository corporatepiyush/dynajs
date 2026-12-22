// covers: integration c:src/builtins/builtin-proxy.c -- conformance ECMAScript proxy: generated programs against a refe
import { suite } from "../lib/kit.js";
import { replayPrograms } from "./replay_programs.js";

await replayPrograms(suite("es-prog-proxy-worst-case"), "proxy");
