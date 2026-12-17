// covers: c:src/dyna-tls.c -- planted CA ignored
// A CA planted beside the executable must not become a trust anchor: only the platform roots are trusted by default.
import { suite } from "../lib/kit.js";
import { makeTempDir, makeDir, writeFile, copyFile, chmod, removeAll } from "dyna:file";
import { Exec, args } from "dyna:sys";

const t = suite("tls_roots_planted");
const CERT = "-----BEGIN CERTIFICATE-----\nMIIC6DCCAdCgAwIBAgIUZffd0t5pGL74tPa9YwrIhxWOSj4wDQYJKoZIhvcNAQEL\nBQAwFDESMBAGA1UEAwwJMTI3LjAuMC4xMB4XDTI2MTAwNTEwMTYxNloXDTM2MTAw\nMjEwMTYxNlowFDESMBAGA1UEAwwJMTI3LjAuMC4xMIIBIjANBgkqhkiG9w0BAQEF\nAAOCAQ8AMIIBCgKCAQEAkRiY/fDaIxRQT+fLAKv/sMAIWN64b3pLe0tefcBAWbsK\nHh1V4KILFabIthLxENs53KSHzKqJfCrZiyDSmpXdkQc2h0lbx3LrHTi1jg3uesb4\nILcFOoPaX/fa3kC6EGVBuu1jl7dpvkS8vGc/Q6+FMWJdome6nTZKeokNyExwsfyw\nqCwwsX50MGRiMPe5ELpxX97ywekrOAX/j61/pVpR/qwGIfzzuSG6ru/vafr/tEDI\nUl0wk2JSazAheKKYr0/Jbm7Q1igTuMxyzwX5+QhA2k+5V3cKuQG3VMuzEI6pZ4hO\nd9NSVBDhGu/YsWlRPk/v7MBRRVgwNO1GT1qy8xtWBwIDAQABozIwMDAdBgNVHQ4E\nFgQUFWMV7e+nFsb3bmUkg0noFrkNIlYwDwYDVR0TAQH/BAUwAwEB/zANBgkqhkiG\n9w0BAQsFAAOCAQEAWK7BGld0af/vobWmKRwBkSp8hQy0m5lvHwGA3EO2WOcR2T9P\nE6gvpnvOI6e1uoPmpsZWZD/Ttu7rB6GFtAl1QnqD8CqhvyNsDg4GYrvt9SfhXKAF\nxNauUZogY7t2Un5TBHK5KQcajLwBUFKHijeVWeCIbKk2j8zppMqv/ycNE+z+67gt\n6I6jnWolyZy7uueGtDvLiggcOD+s9a6RsHftgZ9GH8ccSYl72TLqR20SYmWbpLLk\niUPKW7e4iUUk9gJ8qOytfcI0ZKpQ9XOi8TzKeOnGJRcd5Qbuex6m1VDCVoAP5LMP\nyXsQyFT5Sem0UPZ46V7Xp8kNi5ZsVLe3D0UZAg==\n-----END CERTIFICATE-----\n";
const KEY = "-----BEGIN PRIVATE KEY-----\nMIIEvAIBADANBgkqhkiG9w0BAQEFAASCBKYwggSiAgEAAoIBAQCRGJj98NojFFBP\n58sAq/+wwAhY3rhvekt7S159wEBZuwoeHVXgogsVpsi2EvEQ2zncpIfMqol8KtmL\nINKald2RBzaHSVvHcusdOLWODe56xvggtwU6g9pf99reQLoQZUG67WOXt2m+RLy8\nZz9Dr4UxYl2iZ7qdNkp6iQ3ITHCx/LCoLDCxfnQwZGIw97kQunFf3vLB6Ss4Bf+P\nrX+lWlH+rAYh/PO5Ibqu7+9p+v+0QMhSXTCTYlJrMCF4opivT8lubtDWKBO4zHLP\nBfn5CEDaT7lXdwq5AbdUy7MQjqlniE5301JUEOEa79ixaVE+T+/swFFFWDA07UZP\nWrLzG1YHAgMBAAECggEABnMyzzcXELAlJygwB1ueBjFt2DrZCruZAhDGUTjBTjvY\n+0sP4j3R2FM4YOpT+mKEc/aBwuth0+SOaczlD9InA1Iaw8YoZPlgJ5sPFxLaIxht\nN1HA0xUWxBAJ6WS0i2i06fuw4wcC6wkLNXoxfxodBaZQcJkZMUaUkQCUCES9oxZ+\nFuiE7fzo/ivepd2XCurom0fVbQTb2un+K4kbzDOtfX5vliF1bZ3NgG30VdBFAqeq\nLw2HHt68ow4bC0ihZqHJyU8I5u0gekdyiimKdBDU8tEkNVMhGRz7kf3iliLp8CfO\nLV0cGUjMQqt7DEA3j/pXZcAkFwZ3qIlVU4yJC8HQgQKBgQDKNbtZuE65QSVQfaOx\nlybDIthtT7rOwfEzVmqyJ/YQT+dhBMcsTJ5/1OjrANrdylyWaae5kxSHd/d37VDY\n7DpAErLAqSVDdDMuyK/SB043eWYD+OWW0Y3BzeqfwTFJ9UC/uToDRzCckutiu7dN\n6+XCiz1iDHDOS4Res3nUkg8EEQKBgQC3sXqyFMrTYpNaqEtHhKcr4OWnWSRTV7Dh\nS7gGFM/HuxOifJsLz5Udt2UmDoF7DTcSgUecG1KFyK9H02chMFnONkmisN/zlgh/\nhN1ssdGdRLo55dT1suYD6Sr0QpRQxAXb2hPZcXCX4W9ldqOAUTFoijUYEW4AKyr/\nFL5e4XDwlwKBgCb8zS6zVpppcSRf1Rv8pMCjC0+oO8B5rGPVmaTYB52FinsuTKjB\n7R2Ak5gcBhcVWVy26lvhe+fSvagl3Zy1j1WjRUvYURL8aJHwp9W7Ct2vTngdmUbH\nCKoBZed/fF1iKCXPNNxE8Z5+xVu4DdO8VAR6jE9HTsi3zsHjoO3Xa4XBAoGAKscc\nCaip6zxDkJMspMURoThIgwZRXU9Ik87sVg42rQ617dsSyFdZJIh297vdD2jucFLG\n+GWsfBdWKmXi2GnIICuoTkjefn1sETZB0nQ+ml9M9vq881LsGfEM3cE7hOuBaceJ\nY9P1IomPRZOxU8qUtQGqh6ZXdZaX9rs/8hySDpUCgYBhy1pT6s71VJ7cxzZ6BV1l\nM/5XFF1e2Ccq6lLrOlfVF0zu6phpnJ3PYW2MATGM7IIYLh6kcVFAn37b1x4sxtFv\n0VCUF1fS40gDYD1G7bRuv4B41TCs4Zl/kgzfskaXFeseET+vRuT3hgd5lXgLy7G+\n1soiigyAahyQtBFN4B9/yg==\n-----END PRIVATE KEY-----\n";

t.test("a CA planted beside the executable is not trusted by default", async (a) => {
    const dir = String(makeTempDir("tls_planted_"));
    let out = "";
    try {
        makeDir(dir + "/tests/corpus", { recursive: true });
        writeFile(dir + "/tests/corpus/ca-bundle.pem", CERT);
        writeFile(dir + "/cert.pem", CERT);
        writeFile(dir + "/key.pem", KEY);
        copyFile(String(args()[0]), dir + "/dynajs");
        chmod(dir + "/dynajs", 0o755);
        writeFile(dir + "/child.js", `
import { TCPServer } from "dyna:net";
import { HTTPClient } from "dyna:http";
const dir = scriptArgs[1];
const srv = new TCPServer({ port: 0, tls: { cert: dir + "/cert.pem", key: dir + "/key.pem" } });
srv.start({ data: (c) => { c.write(new TextEncoder().encode("HTTP/1.1 200 OK\\r\\nContent-Length: 2\\r\\nConnection: close\\r\\n\\r\\nok")); } });
const c = new HTTPClient();
c.setTimeout(5000);
try { await c.get("https://127.0.0.1:" + srv.port + "/"); print("TRUSTED"); }
catch (e) { print("REJECTED " + e.message); }
c.close();
srv.close();
`);
        const r = await Exec(dir + "/dynajs", [dir + "/child.js", dir], { timeoutMs: 30000 });
        out = String(r.stdout) + String(r.stderr);
    } finally {
        removeAll(dir);
    }
    a.ok(out.startsWith("REJECTED") && /certificate/i.test(out), "a CA next to the executable was trusted or the probe broke: " + out);
});

await t.run();
