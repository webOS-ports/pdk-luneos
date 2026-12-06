/*
 * PDK plugins in a web app's page (webOS "hybrid" apps), on LuneOS.
 *
 * A page names a plugin with <object type="application/x-palm-remote">:
 *   Mojo:  <param name="exe" value="plugin"> and <param name="Param1" ...>
 *   Enyo:  enyo.Hybrid, attributes exe="plugin" param1="..."
 * webOS's browser ran the executable and gave the element the functions the
 * plugin registered, called synchronously (the plugin's reply is the return
 * value, its exception thrown), and called the element's own functions when
 * the plugin called PDL_CallJS. enyo.Hybrid also listens on the element's
 * __PDL_PluginStatusChange__ for "connected", "ready" and "disconnected".
 *
 * Here pdk-hybridd on 127.0.0.1 runs the plugin (pdk-luneos,
 * docs/hybrid.md). Calls are synchronous XMLHttpRequests to it; the
 * plugin's calls and status arrive on an event stream, which also tells
 * pdk-hybridd the page is still there.
 *
 * Loaded by mojo-compat.js and enyo.js for every legacy app; it does nothing
 * until such an element is in the page.
 */
/*jslint browser: true */
(function () {
	"use strict";

	if (window.__luneosPdkHybrid) {
		return;
	}
	var BASE = "http://127.0.0.1:47391";
	var TYPE = "application/x-palm-remote";
	var hybrid = window.__luneosPdkHybrid = { base: BASE, plugins: [] };

	function isPluginObject(node) {
		return node && node.nodeType === 1 && node.tagName === "OBJECT" &&
			String(node.getAttribute("type") || node.type || "").toLowerCase() === TYPE;
	}

	// <param name="..."> children, by lower-cased name
	function paramChildren(el) {
		var out = {}, i, c;
		for (i = 0; i < el.children.length; i++) {
			c = el.children[i];
			if (c.tagName === "PARAM" && c.getAttribute("name")) {
				out[c.getAttribute("name").toLowerCase()] = c.getAttribute("value") || "";
			}
		}
		return out;
	}

	function executable(el) {
		return el.getAttribute("exe") || paramChildren(el).exe || "";
	}

	// Param1..ParamN, from attributes or <param> children, until the first gap
	function parameters(el) {
		var kids = paramChildren(el), out = [], i, v;
		for (i = 1; i < 64; i++) {
			v = el.getAttribute("param" + i);
			if (v === null) {
				v = kids["param" + i];
			}
			if (v === undefined || v === null) {
				break;
			}
			out.push(String(v));
		}
		return out;
	}

	function size(el, name) {
		var v = parseInt(el.getAttribute(name) || el[name] || "0", 10);
		return isNaN(v) || v < 0 ? 0 : v;
	}

	// A JavaScript value as the plugin's C string: webOS's plugin bridge took
	// strings, numbers and booleans as their text.
	function text(v) {
		if (v === null || v === undefined) {
			return "";
		}
		return String(v);
	}

	// form encoding that survives a lone surrogate (encodeURIComponent throws)
	function enc(s) {
		try {
			return encodeURIComponent(s);
		} catch (e) {
			return encodeURIComponent(s.replace(/[\ud800-\udfff]/g, "�"));
		}
	}

	function post(path, fields) {
		var body = [], i, x = new XMLHttpRequest();
		for (i = 0; i < fields.length; i++) {
			body.push(fields[i][0] + "=" + enc(fields[i][1]));
		}
		x.open("POST", BASE + path, false);
		x.setRequestHeader("Content-Type", "text/plain");
		x.send(body.join("&"));
		return JSON.parse(x.responseText || "{}");
	}

	function status(el, s) {
		var f = el.__PDL_PluginStatusChange__;
		if (typeof f === "function") {
			try {
				f.call(el, s);
			} catch (e) {
				console.error("PDK plugin status " + s + ": " + e);
			}
		}
	}

	function method(plugin, name) {
		var f = function () {
			var fields = [["fn", name]], i, r;
			if (plugin.state !== "ready") {
				throw new Error("PDK plugin not ready");
			}
			for (i = 0; i < arguments.length; i++) {
				fields.push(["a", text(arguments[i])]);
			}
			try {
				r = post("/call?id=" + plugin.id, fields);
			} catch (e) {
				throw new Error("PDK plugin not reachable: " + e.message);
			}
			if (r.x !== undefined) {
				throw new Error(r.x);
			}
			return r.r === undefined ? "" : r.r;
		};
		f.__luneosPdkMethod = true;
		return f;
	}

	function onEvent(plugin, msg) {
		var el = plugin.el, i, f;
		if (msg.t === "status") {
			if (msg.v === "disconnected") {
				plugin.state = "gone";
				if (plugin.events) {
					plugin.events.close();
				}
			}
			status(el, msg.v);
		} else if (msg.t === "ready") {
			plugin.names = msg.names || [];
			for (i = 0; i < plugin.names.length; i++) {
				el[plugin.names[i]] = method(plugin, plugin.names[i]);
			}
			plugin.state = "ready";
			status(el, "ready");
		} else if (msg.t === "call") {
			f = el[msg.fn];
			if (typeof f === "function") {
				try {
					f.apply(el, msg.args || []);
				} catch (e2) {
					console.error("PDK plugin call to " + msg.fn + ": " + e2 + (e2 && e2.stack ? "\n" + e2.stack : ""));
				}
			} else {
				console.warn("PDK plugin called " + msg.fn + ", which the page does not have");
			}
		}
	}

	function start(el) {
		var exe = executable(el), plugin, r, fields, p, i;
		if (!exe || el.__luneosPdkPlugin) {
			return;
		}
		plugin = el.__luneosPdkPlugin = { el: el, exe: exe, state: "starting", id: null, events: null };
		hybrid.plugins.push(plugin);
		fields = [["exe", exe], ["width", String(size(el, "width"))], ["height", String(size(el, "height"))]];
		p = parameters(el);
		for (i = 0; i < p.length; i++) {
			fields.push(["param", p[i]]);
		}
		try {
			r = post("/start", fields);
		} catch (e) {
			r = { error: String(e && e.message) };
		}
		if (!r.id) {
			plugin.state = "gone";
			console.error("PDK plugin " + exe + " not started: " + r.error);
			setTimeout(function () { status(el, "disconnected"); }, 0);
			return;
		}
		plugin.id = r.id;
		plugin.events = new EventSource(BASE + "/events?id=" + r.id);
		plugin.events.onmessage = function (ev) {
			var msg;
			try {
				msg = JSON.parse(ev.data);
			} catch (e3) {
				return;
			}
			onEvent(plugin, msg);
		};
	}

	function stop(el) {
		var plugin = el.__luneosPdkPlugin, i;
		if (!plugin) {
			return;
		}
		el.__luneosPdkPlugin = null;
		for (i = 0; plugin.names && i < plugin.names.length; i++) {
			if (el[plugin.names[i]] && el[plugin.names[i]].__luneosPdkMethod) {
				delete el[plugin.names[i]];
			}
		}
		if (plugin.events) {
			plugin.events.close();
		}
		if (plugin.id && plugin.state !== "gone") {
			try {
				post("/stop?id=" + plugin.id, []);
			} catch (e) {}
		}
		plugin.state = "gone";
		hybrid.plugins.splice(hybrid.plugins.indexOf(plugin), 1);
	}

	function each(root, fn) {
		var list, i;
		if (isPluginObject(root)) {
			fn(root);
		}
		if (root.querySelectorAll) {
			list = root.querySelectorAll("object");
			for (i = 0; i < list.length; i++) {
				if (isPluginObject(list[i])) {
					fn(list[i]);
				}
			}
		}
	}

	// An element can be put in the page before its <param name="exe"> is (it
	// is often built with createElement), and moved from one place to another
	// (removed, then added): it is looked at once the change is complete.
	var pending = [];
	var scheduled = false;
	function later(el) {
		if (pending.indexOf(el) < 0) {
			pending.push(el);
		}
		if (!scheduled) {
			scheduled = true;
			setTimeout(settle, 0);
		}
	}
	function settle() {
		var list = pending, i, el;
		pending = [];
		scheduled = false;
		for (i = 0; i < list.length; i++) {
			el = list[i];
			if (el.isConnected && isPluginObject(el)) {
				start(el);
			} else if (!el.isConnected && el.__luneosPdkPlugin &&
					String(el.getAttribute("x-palm-cache-plugin")).toLowerCase() !== "true") {
				stop(el);
			}
		}
	}

	function watch() {
		each(document, later);
		new MutationObserver(function (records) {
			var r, i, j, n;
			for (i = 0; i < records.length; i++) {
				r = records[i];
				if (r.type === "attributes" || r.type === "childList") {
					// a <param> or exe/type set on an element already in place
					n = r.target;
					while (n && n.nodeType === 1 && n.tagName !== "OBJECT") {
						n = n.parentNode;
					}
					if (n && isPluginObject(n)) {
						later(n);
					}
				}
				for (j = 0; r.addedNodes && j < r.addedNodes.length; j++) {
					if (r.addedNodes[j].nodeType === 1) {
						each(r.addedNodes[j], later);
					}
				}
				for (j = 0; r.removedNodes && j < r.removedNodes.length; j++) {
					if (r.removedNodes[j].nodeType === 1) {
						each(r.removedNodes[j], function (el) {
							if (el.__luneosPdkPlugin) {
								later(el);
							}
						});
					}
				}
			}
		}).observe(document, { childList: true, subtree: true, attributes: true,
			attributeFilter: ["type", "exe", "name", "value"] });
	}

	watch();
}());
