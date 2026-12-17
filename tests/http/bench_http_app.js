import { App } from "dyna:http";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

const port = parseInt(scriptArgs[1] || "8099", 10);
const uptime = parseInt(scriptArgs[2] || "30000", 10);

const app = new App({ port });

app.rpc("/rpc", {
    ping: () => "pong",
    add: ([a, b]) => a + b,
    record: ([i]) => ({
        id: i,
        name: "record-name-" + i,
        path: "/api/v1/resource/" + i,
        active: (i & 1) === 0,
        score: i * 1.5
    }),
});

app.start();
print("LISTENING " + app.port);

{
    const pf = sys.getEnv("DYNA_BENCH_PORT_FILE");
    if (pf) { file.writeFile(pf, String(app.port)); }
}


setTimeout(() => { app.close(); }, uptime);
