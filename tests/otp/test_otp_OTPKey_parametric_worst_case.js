// covers: contract dyna:otp.* -- dyna:otp.OTPKey: parsers on generated valid, damaged and unstructured input, built in
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, NUM, join } from "../lib/grammar.js";
import { keyURIParse } from "dyna:otp";

const t = suite("otp-parsers-worst-case-OTPKey");

// input grammars
const otpauth = (r) => r.pick(["otpauth", "OTPAUTH", "http"]) + "://" + r.pick(["totp", "hotp", "x", ""]) + "/" + r.pick(["a", "Iss:a%40b", "", "%", "a:b:c"]) + "?" + join(r, r.int(6), () => r.pick(["secret=JBSWY3DPEHPK3PXP", "secret=", "secret=!!", "issuer=Iss", "digits=" + r.int(12), "period=" + r.pick(["0", "30", "-1", "1e9"]), "counter=" + NUM(r), "algorithm=" + r.pick(["SHA1", "SHA256", "SHA512", "MD5"]), "x=%"]), "&");

parserCase(t, "otp.OTPKey.keyURIParse", "text", sanScale(3000, 300), 1000, otpauth, (v) => keyURIParse(v));

await t.run();
