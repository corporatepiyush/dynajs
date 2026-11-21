import { HTTPServerAsync } from "dyna:http";
const port = parseInt(scriptArgs[1] || "18099", 10);
const uptime = parseInt(scriptArgs[2] || "12000", 10);
const s = new HTTPServerAsync({ port, routes: { "/": "hello world\n" } });
s.start();
print("LISTENING " + s.port);
setTimeout(() => { s.close(); print("closed clean"); }, uptime);
