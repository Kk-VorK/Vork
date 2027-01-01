# Vork TypeScript/JavaScript SDK (`vork-sdk` 3.2.1)

Zero-dependency ESM client and high-level store for the `vork-http` REST/JSON
bridge. Requires Node.js 18+ (uses the built-in `fetch` and `node:fs` APIs) and
ships TypeScript declarations in `src/index.d.ts`.

```js
import { VorkClient, VorkStore } from "./sdk/typescript/src/index.js";

const client = new VorkClient({
  baseUrl: "http://127.0.0.1:8085",
  token: process.env.VORK_HTTP_TOKEN,
  vault: "my_service",
});

await client.create_table("sessions");
await client.put("sessions", "node_pos", [10.5, -3.2, 42.0]);
await client.put("sessions", "blob", new Uint8Array([1, 2, 3, 4]));
await client.capture_moment("sessions", "start_snap", "startup");
const position = await client.get("sessions", "node_pos"); // [10.5, -3.2, 42]
await client.save();

// Cluster diagnostics and overlay administration are first-class methods.
const cluster = await client.cluster_status();
const targeted = await client.cluster_sync();
await client.mount_overlay("prod_view", "work", "prod");
const overlay = await client.overlay_status("prod_view");
await client.merge_overlay("prod_view");

const store = new VorkStore({ token: process.env.VORK_HTTP_TOKEN, vault: "my_service" });
await store.put_row("users", "alice", { name: "Alice", active: true });
const rows = await store.query_rows("users", { prefix: "a" });
```

Authentication resolves `options.token`, then `VORK_HTTP_TOKEN` /
`KLIB_HTTP_TOKEN`, then the token file (default `/etc/vorkd/http.token`). The
token must contain at least 32 characters.

Run the integration tests against a live `vork-http` instance:

```bash
VORK_HTTP_URL=http://127.0.0.1:8085 VORK_HTTP_TOKEN=... npm test
```
