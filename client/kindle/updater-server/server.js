#!/usr/bin/env node
/**
 * Surf Kindle PW5 Auto-Updater Server (Zero dependencies)
 *
 * Serves the latest built files from ../out/kindle-root/ over LAN HTTP
 * so your Kindle Paperwhite 5 can pull updates over Wi-Fi with one tap.
 *
 * Usage:
 *   node updater-server/server.js [port] [kindle-root-dir]
 * Default port: 18090
 */

const http = require("http");
const fs = require("fs");
const path = require("path");
const crypto = require("crypto");
const os = require("os");

const PORT = parseInt(process.argv[2] || process.env.SURF_UPDATER_PORT || "18090", 10);
const ROOT_DIR = path.resolve(
  process.argv[3] || path.join(__dirname, "..", "out", "kindle-root")
);

function walkFiles(dir, base = dir) {
  let results = [];
  if (!fs.existsSync(dir)) return results;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) {
      results = results.concat(walkFiles(full, base));
    } else if (entry.isFile()) {
      const rel = path.relative(base, full).split(path.sep).join("/");
      const data = fs.readFileSync(full);
      const sha256 = crypto.createHash("sha256").update(data).digest("hex");
      const stat = fs.statSync(full);
      const isExec = rel.endsWith(".sh") || rel.endsWith("/surf-kindle") ? 1 : 0;
      results.push({
        path: rel,
        size: stat.size,
        mtime: stat.mtime.toISOString(),
        sha256,
        exec: isExec,
      });
    }
  }
  return results.sort((a, b) => a.path.localeCompare(b.path));
}

function getLanIps() {
  const ips = [];
  const ifaces = os.networkInterfaces();
  for (const name of Object.keys(ifaces)) {
    for (const info of ifaces[name] || []) {
      if (info.family === "IPv4" && !info.internal) {
        ips.push({ name, address: info.address });
      }
    }
  }
  return ips;
}

const server = http.createServer((req, res) => {
  const urlPath = decodeURIComponent((req.url || "/").split("?")[0]);
  const ts = new Date().toISOString().slice(11, 19);
  console.log(`[${ts}] ${req.socket.remoteAddress} ${req.method} ${urlPath}`);

  if (urlPath === "/" || urlPath === "/status") {
    const files = walkFiles(ROOT_DIR);
    res.writeHead(200, { "Content-Type": "text/plain; charset=utf-8" });
    res.end(
      `Surf Kindle PW5 Auto-Updater Server\n` +
        `Root: ${ROOT_DIR}\n` +
        `Files (${files.length}):\n` +
        files.map((f) => `  ${f.sha256.slice(0, 12)}  ${String(f.size).padStart(9)}  ${f.path}`).join("\n") +
        `\n`
    );
    return;
  }

  /* Plain-text manifest for BusyBox sh on Kindle: "<sha256>|<exec>|<relpath>" */
  if (urlPath === "/manifest.txt") {
    const files = walkFiles(ROOT_DIR);
    const body = files.map((f) => `${f.sha256}|${f.exec}|${f.path}`).join("\n") + "\n";
    res.writeHead(200, { "Content-Type": "text/plain; charset=utf-8" });
    res.end(body);
    return;
  }

  if (urlPath === "/manifest.json") {
    const files = walkFiles(ROOT_DIR);
    res.writeHead(200, { "Content-Type": "application/json; charset=utf-8" });
    res.end(JSON.stringify({ root: ROOT_DIR, files }, null, 2));
    return;
  }

  if (urlPath.startsWith("/files/")) {
    const rel = urlPath.slice("/files/".length);
    const full = path.resolve(ROOT_DIR, rel);
    if (!full.startsWith(ROOT_DIR + path.sep) || !fs.existsSync(full) || !fs.statSync(full).isFile()) {
      res.writeHead(404, { "Content-Type": "text/plain" });
      res.end("Not found\n");
      return;
    }
    const stat = fs.statSync(full);
    res.writeHead(200, {
      "Content-Type": "application/octet-stream",
      "Content-Length": stat.size,
    });
    fs.createReadStream(full).pipe(res);
    return;
  }

  res.writeHead(404, { "Content-Type": "text/plain" });
  res.end("Not found\n");
});

server.listen(PORT, "0.0.0.0", () => {
  console.log("========================================================");
  console.log("  Surf Kindle PW5 Auto-Updater Server");
  console.log("========================================================");
  console.log(`  Serving: ${ROOT_DIR}`);
  console.log(`  Port:    ${PORT}`);
  const ips = getLanIps();
  if (ips.length > 0) {
    console.log("  Local URLs:");
    for (const ip of ips) {
      console.log(`    http://${ip.address}:${PORT}  (${ip.name})`);
    }
  }
  console.log("  On Kindle: Tap 'Update from PC (Wi-Fi)' in Surf menu");
  console.log("             or tap 'Surf Update' in your Kindle Library.");
  console.log("========================================================");
});
