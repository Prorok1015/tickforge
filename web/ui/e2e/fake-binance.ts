// A local stand-in for Binance's public REST and WebSocket hosts, so live tests never
// touch the network. The page selects it with ?feed=http://127.0.0.1:PORT. It serves
// exchangeInfo and depth snapshots over HTTP and plays stream messages to each WebSocket
// connection with a minimal RFC 6455 server (text frames out; client frames ignored).
import { createHash } from "node:crypto";
import { createServer, type Server } from "node:http";
import type { AddressInfo, Socket } from "node:net";

export interface Script {
  metadata: string;
  snapshots: string[];        // answers to depth requests, in order; then HTTP 500
  connections: string[][];    // stream messages of each connection, in order
  dropFirst: boolean;         // end the first connection abruptly after its messages
  gapMs: number;              // pause between messages
}

export interface FakeBinance {
  url: string;                // http://127.0.0.1:PORT
  requests: string[];
  connections: number;
  close(): Promise<void>;
}

function frame(text: string): Buffer {
  const payload = Buffer.from(text, "utf8");
  const length = payload.length;
  const head = length < 126 ? Buffer.from([0x81, length])
    : length < 65536 ? Buffer.from([0x81, 126, length >> 8, length & 0xff])
    : Buffer.concat([Buffer.from([0x81, 127]), (() => { const b = Buffer.alloc(8); b.writeBigUInt64BE(BigInt(length)); return b; })()]);
  return Buffer.concat([head, payload]);
}

const sleep = (ms: number) => new Promise((resolve) => setTimeout(resolve, ms));

export async function startFakeBinance(script: Script): Promise<FakeBinance> {
  const sockets = new Set<Socket>();
  let snapshot = 0;
  const server: Server = createServer((request, response) => {
    const url = new URL(request.url ?? "/", "http://localhost");
    fake.requests.push(url.pathname + url.search);
    const body = url.pathname === "/api/v3/exchangeInfo" ? script.metadata : script.snapshots[snapshot++];
    response.writeHead(body ? 200 : 500, { "Content-Type": "application/json", "Access-Control-Allow-Origin": "*" });
    response.end(body ?? "{}");
  });
  server.on("upgrade", (request, socket: Socket) => {
    sockets.add(socket);
    socket.on("error", () => {});
    socket.on("close", () => sockets.delete(socket));
    const accept = createHash("sha1")
      .update(`${request.headers["sec-websocket-key"]}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`).digest("base64");
    socket.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
    const index = fake.connections++;
    void (async () => {
      for (const message of script.connections[index] ?? []) {
        await sleep(script.gapMs);
        if (socket.destroyed) return;
        socket.write(frame(message));
      }
      // No close handshake: the browser sees an abnormal closure (1006), like a dropped link.
      if (script.dropFirst && index === 0) socket.destroy();
    })();
  });
  await new Promise<void>((resolve) => server.listen(0, "127.0.0.1", resolve));
  const fake: FakeBinance = {
    url: `http://127.0.0.1:${(server.address() as AddressInfo).port}`,
    requests: [],
    connections: 0,
    close: () => new Promise<void>((resolve) => {
      for (const socket of sockets) socket.destroy();
      server.close(() => resolve());
    }),
  };
  return fake;
}
