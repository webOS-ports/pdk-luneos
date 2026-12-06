// web/hybrid.js in a real browser, against pdk-hybridd and the fake plugin.
//
//   node tests/test_hybrid_page.js <pdk-hybridd> <fake_plugin> [chromium]
//
// The page is a file:// page, as a legacy app's is; the Referer WAM sends
// for one (file://<app id>-webos/) is set over the DevTools protocol.
"use strict";
const fs = require("fs"), os = require("os"), path = require("path"), cp = require("child_process");
const assert = require("assert");

const [DAEMON, PLUGIN] = process.argv.slice(2, 4).map((p) => path.resolve(p));
const CHROMIUM = process.argv[4] || "chromium";
const APP = "com.example.hybrid";
const HYBRID_JS = path.join(__dirname, "..", "web", "hybrid.js");
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

// under $HOME: a snap Chromium can not read the system temporary folder
const base = path.join(os.homedir(), "claude-scratch", "legacycompat", "hybrid");
fs.mkdirSync(base, { recursive: true });
const tmp = fs.mkdtempSync(path.join(base, "pagetest-"));
const apps = path.join(tmp, "apps"), app = path.join(apps, APP);
fs.mkdirSync(path.join(app, "bin"), { recursive: true });
fs.writeFileSync(path.join(app, "appinfo.json"), JSON.stringify({ id: APP, "plug-ins": true }));
fs.copyFileSync(PLUGIN, path.join(app, "plugin"));
fs.copyFileSync(PLUGIN, path.join(app, "bin", "plugin2"));
fs.chmodSync(path.join(app, "plugin"), 0o755);
fs.chmodSync(path.join(app, "bin", "plugin2"), 0o755);
const pids = path.join(tmp, "pids");
const run = path.join(tmp, "pdk-run");
fs.writeFileSync(run, '#!/bin/sh\nd=$1; b=$2; shift 2\ncd "$d" || exit 1\necho "$$" >> "$PIDS"\nexec "./$b" "$b" "$@"\n');
fs.chmodSync(run, 0o755);
const page = path.join(tmp, "page");
fs.mkdirSync(page);
fs.copyFileSync(HYBRID_JS, path.join(page, "hybrid.js"));
// a Mojo app's page: the element is there before the framework, so before hybrid.js
fs.writeFileSync(path.join(page, "index.html"), `<!DOCTYPE html><html><head>
<object type="application/x-palm-remote" id="mojo" height="0" width="0" x-palm-pass-event="false">
<param name="appid" value="${APP}"><param name="exe" value="plugin">
<param name="Param1" value="p one"><param name="Param2" value="{&quot;a&quot;:1}">
</object>
<script>
window.statuses = {};
document.getElementById("mojo").__PDL_PluginStatusChange__ = function (s) {
	(window.statuses[this.id] = window.statuses[this.id] || []).push(s);
};
</script>
<script src="hybrid.js"></script>
</head><body></body></html>`);

const procs = [];
const closers = [];
function spawn(cmd, args, env) {
	const p = cp.spawn(cmd, args, { env: Object.assign({}, process.env, env || {}), stdio: ["ignore", "ignore", "pipe"] });
	let err = "";
	p.stderr.on("data", (d) => { err += d; });
	p.log = () => err;
	procs.push(p);
	return p;
}
function alive(pid) {
	try {
		process.kill(pid, 0);
	} catch (e) {
		return false;
	}
	try {
		return fs.readFileSync(`/proc/${pid}/stat`, "utf8").split(" ")[2] !== "Z";
	} catch (e) {
		return false;
	}
}
function pidList() {
	return fs.existsSync(pids) ? fs.readFileSync(pids, "utf8").trim().split("\n").filter(Boolean).map(Number) : [];
}
async function until(fn, ms, what) {
	const end = Date.now() + ms;
	for (;;) {
		const v = await fn();
		if (v) return v;
		if (Date.now() > end) throw new Error("timed out: " + what);
		await sleep(50);
	}
}

class Page {
	constructor(ws) {
		this.ws = ws;
		this.n = 0;
		this.wait = new Map();
		this.console = [];
		ws.onmessage = (m) => {
			const d = JSON.parse(m.data);
			if (d.id && this.wait.has(d.id)) {
				this.wait.get(d.id)(d);
				this.wait.delete(d.id);
			} else if (d.method === "Runtime.consoleAPICalled") {
				this.console.push(d.params.type + ": " + d.params.args.map((a) => a.value).join(" "));
			}
		};
	}
	send(method, params) {
		const id = ++this.n;
		this.ws.send(JSON.stringify({ id, method, params: params || {} }));
		return new Promise((r) => this.wait.set(id, r));
	}
	async eval(expr) {
		const r = await this.send("Runtime.evaluate", { expression: expr, awaitPromise: true, returnByValue: true });
		if (r.result.exceptionDetails) {
			throw new Error("page: " + (r.result.exceptionDetails.exception || {}).description);
		}
		return r.result.result.value;
	}
}

let checks = 0;
let debug = async () => "";
function ok(c, m) {
	checks++;
	assert(c, m);
}

async function main() {
	// WAM sends a legacy page's requests with Referer file://<app id>-webos/...;
	// Chromium sends none from a file:// page and will not be told to, so the
	// page's requests go through this, which adds it, to pdk-hybridd behind
	const http = require("http");
	const proxy = http.createServer((req, res) => {
		const headers = Object.assign({}, req.headers, { referer: `file://${APP}-webos/index.html` });
		const up = http.request({ host: "127.0.0.1", port: 47392, method: req.method, path: req.url, headers }, (r) => {
			res.writeHead(r.statusCode, r.headers);
			r.pipe(res);
		});
		up.on("error", () => res.destroy());
		res.on("close", () => up.destroy());
		req.pipe(up);
	});
	await new Promise((r) => proxy.listen(47391, "127.0.0.1", r));
	closers.push(() => proxy.close());
	const daemon = spawn(DAEMON, ["--port", "47392", "--pdk-run", run, "--apps", apps, "--log-dir", tmp,
		"--grace", "1", "--first-grace", "3", "--call-timeout", "2"], { PIDS: pids });
	await until(() => /listening/.test(daemon.log()), 5000, "daemon");
	const prof = path.join(tmp, "profile");
	const chrome = spawn(CHROMIUM, ["--headless=new", "--remote-debugging-port=19223", "--user-data-dir=" + prof,
		"--no-first-run", "about:blank"]);
	const ver = await until(async () => {
		try {
			return await (await fetch("http://127.0.0.1:19223/json/list")).json();
		} catch (e) {
			return null;
		}
	}, 20000, "chromium");
	const target = ver.find((t) => t.type === "page");
	const ws = new WebSocket(target.webSocketDebuggerUrl);
	await new Promise((r) => { ws.onopen = r; });
	const p = new Page(ws);
	debug = async () => "page console:\n  " + p.console.join("\n  ") + "\ndaemon:\n" + daemon.log() +
		"\nplugins: " + JSON.stringify(await p.eval("JSON.stringify((window.__luneosPdkHybrid || {plugins: []}).plugins.map(x => [x.el.id, x.state, x.id]))").catch((e) => String(e)));
	await p.send("Runtime.enable");

	await p.send("Page.enable");
	await p.send("Page.navigate", { url: "file://" + path.join(page, "index.html") });
	await until(() => p.eval("document.readyState === 'complete' && !!window.__luneosPdkHybrid"), 10000, "page");

	// --- a Mojo element, there before hybrid.js -------------------------------------
	await until(() => p.eval("window.__luneosPdkHybrid.plugins.length === 1 && window.__luneosPdkHybrid.plugins[0].state === 'ready'"), 10000, "mojo ready");
	ok(JSON.stringify(await p.eval("statuses.mojo")) === '["connected","ready"]', "status: connected, then ready");
	ok(await p.eval("typeof document.getElementById('mojo').echo") === "function", "the plugin's functions are on the element");
	ok(await p.eval("document.getElementById('mojo').echo('a', 1, true, null, undefined, 'é&=')") === "a|1|true|||é&=",
		"arguments as text, the reply returned");
	ok(await p.eval("try { document.getElementById('mojo').boom(); 'no' } catch (e) { e.message }") === "boom", "the plugin's exception thrown");
	ok(await p.eval("document.getElementById('mojo').argv()") === 'plugin|p one|{"a":1}', "Param1..N from <param>, in order");
	ok(await p.eval("document.getElementById('mojo').env('PDK_HYBRID_HEIGHT')") === "0", "size given");
	ok(await p.eval("document.getElementById('mojo').bytes()") === "�|é|\"|\\|\n", "text as the plugin sent it");
	ok(await p.eval("document.getElementById('mojo').nosuch === undefined"), "no other functions");
	// PDL_CallJS: the element's own function, with the plugin's arguments
	await p.eval("document.getElementById('mojo').cb = function () { window.got = [this.id].concat([].slice.call(arguments)); }");
	ok(await p.eval("document.getElementById('mojo').callme('cb', 'x', 'y z')") === "called", "callme replied");
	ok(JSON.stringify(await until(() => p.eval("window.got"), 5000, "callback")) === '["mojo","x","y z"]', "plugin called the page");
	await p.eval("document.getElementById('mojo').callme('nothere')");
	await until(() => p.console.some((l) => /called nothere/.test(l)), 5000, "warning for a missing function");
	ok(true, "a call to a missing function is reported");

	// --- built with createElement, its <param> added later -------------------------
	await p.eval(`(() => {
		const o = document.createElement("object");
		o.id = "late"; o.type = "application/x-palm-remote"; o.setAttribute("width", "1"); o.setAttribute("height", "1");
		document.body.appendChild(o);
		setTimeout(() => {
			const a = document.createElement("param"); a.name = "exe"; a.value = "plugin"; o.appendChild(a);
		}, 100);
	})()`);
	await until(() => p.eval("typeof document.getElementById('late').echo === 'function'"), 10000, "late ready");
	ok(await p.eval("document.getElementById('late').echo('L')") === "L", "a late <param> starts it");
	ok(await p.eval("window.__luneosPdkHybrid.plugins.length") === 2, "started once");

	// --- enyo.Hybrid: attributes --------------------------------------------------------
	await p.eval(`(() => {
		const o = document.createElement("object");
		o.id = "enyo";
		o.setAttribute("type", "application/x-palm-remote");
		o.setAttribute("exe", "bin/plugin2");
		o.setAttribute("param1", "q1");
		o.setAttribute("param2", "");
		o.setAttribute("param4", "after a gap");
		o.setAttribute("width", "320");
		o.__PDL_PluginStatusChange__ = function (s) { (window.statuses.enyo = window.statuses.enyo || []).push(s); };
		document.body.appendChild(o);
	})()`);
	await until(() => p.eval("(window.statuses.enyo || []).indexOf('ready') >= 0"), 10000, "enyo ready");
	ok(await p.eval("document.getElementById('enyo').argv()") === "bin/plugin2|q1|", "param1..N from attributes, to the first gap");
	ok(await p.eval("document.getElementById('enyo').env('PDK_HYBRID_WIDTH')") === "320", "width given");

	// --- moved: the same plugin ----------------------------------------------------------
	const before = await p.eval("window.__luneosPdkHybrid.plugins.find(x => x.el.id === 'late').id");
	await p.eval("(() => { const o = document.getElementById('late'); const d = document.createElement('div'); document.body.appendChild(d); d.appendChild(o); })()");
	await sleep(300);
	ok(await p.eval("window.__luneosPdkHybrid.plugins.find(x => x.el.id === 'late').id") === before, "moved, not restarted");
	ok(await p.eval("document.getElementById('late').echo('still')") === "still", "and still answers");

	// --- removed: stopped, unless cached ---------------------------------------------------
	const n = pidList().length;
	ok(n === 3, "three plugins ran, " + n);
	await p.eval("document.getElementById('late').setAttribute('x-palm-cache-plugin', 'true'); document.getElementById('late').remove()");
	await p.eval("document.getElementById('enyo').remove()");
	await until(() => p.eval("(window.statuses.enyo || []).length && window.__luneosPdkHybrid.plugins.length === 2"), 5000, "enyo forgotten");
	const [mojoPid, latePid, enyoPid] = pidList();
	await until(() => !alive(enyoPid), 5000, "removed plugin stopped");
	ok(alive(latePid) && alive(mojoPid), "a cached plugin and the others run on");
	ok(await p.eval("typeof window.__luneosPdkHybrid.plugins.find(x => x.el.id === 'late')") === "object", "cached one kept");

	// --- a plugin that is not there ----------------------------------------------------------
	await p.eval(`(() => {
		const o = document.createElement("object");
		o.id = "missing"; o.type = "application/x-palm-remote"; o.setAttribute("exe", "nosuch");
		o.__PDL_PluginStatusChange__ = function (s) { (window.statuses.missing = window.statuses.missing || []).push(s); };
		document.body.appendChild(o);
	})()`);
	await until(() => p.eval("(window.statuses.missing || []).length"), 5000, "missing status");
	ok(JSON.stringify(await p.eval("statuses.missing")) === '["disconnected"]', "a missing plugin is disconnected");

	// --- the plugin exits ----------------------------------------------------------------
	ok(await p.eval("try { document.getElementById('mojo').quit(); 'no' } catch (e) { e.message }") === "PDK plugin has gone", "quit");
	await until(() => p.eval("statuses.mojo.indexOf('disconnected') >= 0"), 5000, "mojo disconnected");
	ok(await p.eval("try { document.getElementById('mojo').echo('x'); 'no' } catch (e) { e.message }") === "PDK plugin not ready",
		"calls after it has gone throw");

	// --- the page goes: its plugins go -------------------------------------------------------
	await p.send("Page.navigate", { url: "about:blank" });
	await until(() => !alive(latePid), 8000, "plugins stopped with the page");
	ok(true, "page gone, plugins stopped");

	ws.close();
	console.log("ok   " + checks + " checks");
}

main().then(() => 0, async (e) => {
	console.error("FAIL " + (e && e.stack || e));
	console.error(await debug());
	return 1;
}).then((code) => {
	for (const c of closers) c();
	for (const p of procs) {
		try {
			p.kill("SIGTERM");
		} catch (e) {}
	}
	setTimeout(() => {
		fs.rmSync(tmp, { recursive: true, force: true });
		process.exit(code);
	}, 800);
});
