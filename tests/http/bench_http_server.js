import { HTTPServer } from "dyna:http";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

const port = parseInt(scriptArgs[1] || "8098", 10);
const workers = parseInt(scriptArgs[2] || "4", 10);
const uptime = parseInt(scriptArgs[3] || "30000", 10);

const server = new HTTPServer({
    port,
    workers,
    routes: {
        "/": "hello world\n",
        "/json": { status: 200, contentType: "application/json",
                   body: JSON.stringify({ msg: "ok", engine: "dynajs" }) },
    },
});
server.start();
print("LISTENING " + server.port);

{
    const pf = sys.getEnv("DYNA_BENCH_PORT_FILE");
    if (pf) { file.writeFile(pf, String(server.port)); }
}


setTimeout(() => { server.close(); }, uptime);
