// Usage: ./dynajs tools/dts-tsc.js   (no options): type-checks dynajs.d.ts and the tests/types .ts files with tsc (strict, noEmit) in .obj-dts-tsc.
// Exit 0 ok, or SKIP when tsc is not installed; 1 on a type error.
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { makeDirQuiet, readOrNull, statOk } from "../tests/lib/sysio.js";
import { system } from "../tests/lib/sysio.js";

const CASES = [
    { dts: "dynajs.d.ts", deps: [], test: null },
    { dts: "dynajs.d.ts", deps: [], bundle: true, tests: ["tests/types/globals/object_types.ts", "tests/types/globals/web_types.ts", "tests/types/globals/proto_types.ts", "tests/types/llm/llm_types.ts", "tests/types/lexparse/lexparse_types.ts", "tests/types/asn1/asn1_types.ts", "tests/types/async/async_types.ts", "tests/types/args/args_types.ts", "tests/types/term/term_types.ts", "tests/types/compress/compress_types.ts", "tests/types/config/config_types.ts", "tests/types/csv/csv_types.ts", "tests/types/dns/dns_types.ts", "tests/types/docdb/docdb_types.ts", "tests/types/encoding/encoding_types.ts", "tests/types/file/file_types.ts", "tests/types/mmapds/mmapds_types.ts", "tests/types/html/html_types.ts", "tests/types/http/http_types.ts", "tests/types/json/json_types.ts", "tests/types/kv/kv_types.ts", "tests/types/ml/ml_types.ts", "tests/types/posix/posix_types.ts", "tests/types/serialize/serialize_types.ts", "tests/types/shared/shared_types.ts", "tests/types/webrtc/webrtc_types.ts", "tests/types/yaml/yaml_types.ts", "tests/types/dataframe/dataframe_types.ts", "tests/types/imap/imap_types.ts", "tests/types/log/log_types.ts", "tests/types/mathx/mathx_types.ts", "tests/types/otp/otp_types.ts", "tests/types/postgres/postgres_types.ts", "tests/types/redis/redis_types.ts", "tests/types/schema/schema_types.ts", "tests/types/scrape/scrape_types.ts", "tests/types/semver/semver_types.ts", "tests/types/smtp/smtp_types.ts", "tests/types/sqlite/sqlite_types.ts", "tests/types/ui/ui_types.ts", "tests/types/url/url_types.ts", "tests/types/unicode/unicode_types.ts", "tests/types/uuid/uuid_types.ts", "tests/types/validate/validate_types.ts", "tests/types/xml/xml_types.ts", "tests/types/shared/slice3_shared_types.ts"] },
];
const TSC = ["/opt/homebrew/bin/tsc", "/usr/local/bin/tsc", "/usr/bin/tsc"].find((p) => statOk(p));
if (!TSC) { print("dts-tsc: SKIP (tsc not installed) ALL-SKIP"); sys.exit(0); }
const cwd = sys.cwd();
const dir = cwd + "/.obj-dts-tsc";
makeDirQuiet(dir, 0o755);
let bad = 0;
for (const c of CASES) {
    const cfg = { compilerOptions: { strict: true, noEmit: true, target: "es2022", module: "es2022", moduleResolution: "bundler",
        lib: ["es2023", "esnext.asynciterable", "esnext.disposable"], types: [] },
        files: [...(c.test && !c.bundle ? ["src/types/prelude.d.ts"] : []), ...c.deps, c.dts, ...(c.tests || [c.test])].filter(Boolean).map((f) => cwd + "/" + f) };
    file.writeFile(dir + "/tsconfig.json", JSON.stringify(cfg));
    const rc = system(["sh", "-c", TSC + " -p " + dir + "/tsconfig.json > " + dir + "/out.txt 2>&1"]);
    const text = readOrNull(dir + "/out.txt") || "";
    const label = c.tests ? c.tests.length + " test files vs " + c.dts : (c.test || c.dts);
    if (rc !== 0 || /error TS/.test(text)) { bad++; print("dts-tsc: FAIL " + label + "\n" + text); }
    else print("dts-tsc: ok " + label);
}
sys.exit(bad ? 1 : 0);
