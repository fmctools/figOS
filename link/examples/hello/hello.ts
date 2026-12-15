// The smallest figOS Link host: it serves the device app "hello", answers "ping" and pushes the time.
//   node hello.ts pair [HOST:PORT]   pair with a device in pairing mode (Settings › Connected devices › Pair)
//   node hello.ts                    serve the devices it paired with (runs in the foreground until Ctrl-C)
//   node hello.ts forget             forget every device it paired with
import { createInterface } from "node:readline/promises";
import { Host, LinkError, Errors } from "../../js/src/index.ts";

const host = await Host.open({ appId: "dev.figos.example.hello", name: "Hello host", log: (l) => console.log(`[link] ${l}`) });

host.serve("hello", {
  caps: ["hello.ping", "hello.time"],
  onRequest: (r) => {
    if (r.path === "ping") return { pong: Date.now() };
    throw new LinkError(Errors.UNKNOWN_PATH, `no ${r.path}`);
  },
  onMessage: (m) => console.log(`${m.device.name} says ${m.path}: ${m.text()}`),
  onConnect: (w) => host.send(w.id, "hello", "time", { now: new Date().toISOString() }),
});
await host.start();

const [cmd, address] = process.argv.slice(2);
if (cmd === "pair") {
  const rl = createInterface({ input: process.stdin, output: process.stdout });
  const w = await host.pair({
    address,
    // the code goes where the user sees it; only their yes confirms
    onCode: async (code, device) => (await rl.question(`${device.name} (key ${device.fingerprint}) shows ${code}? Same code on the device? [y/N] `)).trim().toLowerCase() === "y",
  });
  rl.close();
  console.log(`paired with ${w.name}; it let this host reach: ${w.granted.join(", ") || "nothing yet"}`);
} else if (cmd === "forget") {
  for (const w of host.devices()) await host.forgetDevice(w.id);
  console.log("forgot every device");
  await host.close();
  process.exit(0);
}
console.log(`serving "hello" on port ${host.port} for ${host.devices().map((w) => w.name).join(", ") || "no device yet"}`);
setInterval(() => { for (const w of host.devices()) if (w.connected) host.send(w.id, "hello", "time", { now: new Date().toISOString() }); }, 10_000);
