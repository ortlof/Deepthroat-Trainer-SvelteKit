import AppKit
import WebKit

/*
 * A tiny WKWebView driver for the local browser checks (macOS only).
 *
 * It loads a URL, runs a JSON list of actions (wait / eval / shot), captures
 * screenshots and reports console, fetch and WebSocket events back as JSON.
 * The headless web view has no display link, so Svelte transitions and CSS
 * animations are completed instantly in the capture script.
 */

struct Action {
    let type: String
    let payload: [String: Any]
}

final class Driver: NSObject, WKNavigationDelegate, WKScriptMessageHandler {
    let webView: WKWebView
    let window: NSWindow
    let actions: [Action]
    let outDir: URL
    var logs: [[String: Any]] = []
    var started = false
    var baseFrame: NSRect

    init(url: URL, width: CGFloat, height: CGFloat, actions: [Action], outDir: URL) {
        self.actions = actions
        self.outDir = outDir
        let config = WKWebViewConfiguration()
        let ucc = WKUserContentController()
        config.userContentController = ucc
        let capture = """
        (function () {
          window.requestAnimationFrame = function (cb) { return setTimeout(function () { cb(performance.now()); }, 16); };
          window.cancelAnimationFrame = function (id) { clearTimeout(id); };
          Element.prototype.animate = function (keyframes, options) {
            var duration = typeof options === 'number' ? options : ((options && options.duration) || 0);
            var anim = { currentTime: duration, playState: 'finished', onfinish: null, effect: null, cancel: function () {}, finish: function () {}, addEventListener: function () {}, removeEventListener: function () {} };
            setTimeout(function () { if (typeof anim.onfinish === 'function') anim.onfinish(); }, 0);
            return anim;
          };
          var post = function (m) { try { window.webkit.messageHandlers.test.postMessage(m); } catch (e) {} };
          ['log', 'warn', 'error'].forEach(function (k) {
            var orig = console[k];
            console[k] = function () {
              var args = Array.prototype.slice.call(arguments);
              try { post({ kind: 'console', level: k, text: args.map(function (a) { return typeof a === 'string' ? a : (a && a.stack) || JSON.stringify(a); }).join(' ') }); } catch (e) {}
              return orig.apply(console, args);
            };
          });
          window.addEventListener('error', function (e) { post({ kind: 'error', text: String(e.message) + ' ' + e.filename + ':' + e.lineno }); });
          window.addEventListener('unhandledrejection', function (e) { post({ kind: 'unhandledrejection', text: String(e.reason) }); });
          var origFetch = window.fetch;
          window.fetch = function (input, init) {
            var url = typeof input === 'string' ? input : (input && input.url);
            var method = (init && init.method) || 'GET';
            var reqBody = init && init.body ? String(init.body) : '';
            return origFetch.apply(window, arguments).then(function (res) {
              var clone = res.clone();
              return clone.text().then(function (body) {
                post({ kind: 'fetch', url: url, method: method, status: res.status, reqBody: reqBody.slice(0, 300), body: body.slice(0, 120) });
                return res;
              }).catch(function () {
                post({ kind: 'fetch', url: url, method: method, status: res.status, reqBody: reqBody.slice(0, 300), body: '' });
                return res;
              });
            }, function (err) {
              post({ kind: 'fetch-error', url: url, text: String(err) });
              throw err;
            });
          };
          if (window.WebSocket) {
            var NativeWS = window.WebSocket;
            window.WebSocket = class extends NativeWS {
              constructor(url, protocols) {
                super(url, protocols);
                this.addEventListener('open', function () { post({ kind: 'ws', text: 'open' }); });
                this.addEventListener('close', function (e) { post({ kind: 'ws', text: 'close ' + (e && e.code) }); });
                this.addEventListener('error', function () { post({ kind: 'ws', text: 'error' }); });
              }
            };
          }
        })();
        """
        ucc.addUserScript(WKUserScript(source: capture, injectionTime: .atDocumentStart, forMainFrameOnly: false))
        self.webView = WKWebView(frame: NSRect(x: 0, y: 0, width: width, height: height), configuration: config)
        self.window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: width, height: height), styleMask: [.borderless], backing: .buffered, defer: false)
        self.baseFrame = NSRect(x: 0, y: 0, width: width, height: height)
        super.init()
        ucc.add(self, name: "test")
        self.webView.navigationDelegate = self
        self.window.contentView = self.webView
        self.webView.load(URLRequest(url: url))
    }

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        if let dict = message.body as? [String: Any] {
            logs.append(dict)
        } else {
            logs.append(["kind": "message", "text": String(describing: message.body)])
        }
    }

    func webView(_ webView: WKWebView, didFail navigation: WKNavigation!, withError error: Error) {
        print("NAV FAIL: \(error)")
    }
    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        print("PROV NAV FAIL: \(error)")
    }

    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        if started { return }
        started = true
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) {
            self.run(0)
        }
    }

    func finish() {
        let logURL = outDir.appendingPathComponent("events.json")
        if let data = try? JSONSerialization.data(withJSONObject: logs, options: [.prettyPrinted]) {
            try? data.write(to: logURL)
        }
        print("EVENTS: \(logs.count) -> \(logURL.path)")
        exit(0)
    }

    func run(_ index: Int) {
        if index >= actions.count {
            finish()
            return
        }
        let action = actions[index]
        switch action.type {
        case "wait":
            let ms = (action.payload["ms"] as? Double) ?? 500
            DispatchQueue.main.asyncAfter(deadline: .now() + ms / 1000.0) { self.run(index + 1) }
        case "eval":
            let label = (action.payload["label"] as? String) ?? "eval"
            let js = (action.payload["js"] as? String) ?? ""
            webView.callAsyncJavaScript(js, arguments: [:], in: nil, in: .page) { result in
                switch result {
                case .success(let value):
                    print("EVAL [\(label)]: \(Self.describe(value))")
                case .failure(let error):
                    print("EVAL ERROR [\(label)]: \(error)")
                }
                self.run(index + 1)
            }
        case "shot":
            let name = (action.payload["name"] as? String) ?? "shot"
            let full = (action.payload["full"] as? Bool) ?? false
            if full {
                let js = """
                return { w: Math.max(document.documentElement.scrollWidth, window.innerWidth), h: Math.max(document.documentElement.scrollHeight, document.body.scrollHeight, window.innerHeight), sy: window.scrollY };
                """
                webView.callAsyncJavaScript(js, arguments: [:], in: nil, in: .page) { result in
                    var targetHeight = self.baseFrame.height
                    if case .success(let value) = result, let info = value as? [String: Any], let h = info["h"] as? Double {
                        targetHeight = min(9000, max(self.baseFrame.height, CGFloat(h)))
                    }
                    self.webView.frame = NSRect(x: 0, y: 0, width: self.baseFrame.width, height: targetHeight)
                    self.window.setContentSize(NSSize(width: self.baseFrame.width, height: targetHeight))
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) {
                        self.snapshot(name: name) {
                            self.webView.frame = self.baseFrame
                            self.window.setContentSize(self.baseFrame.size)
                            self.run(index + 1)
                        }
                    }
                }
            } else {
                snapshot(name: name) { self.run(index + 1) }
            }
        default:
            print("UNKNOWN ACTION \(action.type)")
            run(index + 1)
        }
    }

    func snapshot(name: String, done: @escaping () -> Void) {
        let config = WKSnapshotConfiguration()
        config.rect = webView.bounds
        webView.takeSnapshot(with: config) { image, error in
            if let error = error {
                print("SHOT ERROR [\(name)]: \(error)")
            } else if let image = image, let tiff = image.tiffRepresentation, let rep = NSBitmapImageRep(data: tiff), let png = rep.representation(using: .png, properties: [:]) {
                let url = self.outDir.appendingPathComponent(name + ".png")
                try? png.write(to: url)
                print("SHOT [\(name)]: \(url.path) \(rep.pixelsWide)x\(rep.pixelsHigh)")
            } else {
                print("SHOT EMPTY [\(name)]")
            }
            done()
        }
    }

    static func describe(_ value: Any?) -> String {
        guard let value = value else { return "nil" }
        if JSONSerialization.isValidJSONObject(value), let data = try? JSONSerialization.data(withJSONObject: value, options: []), let s = String(data: data, encoding: .utf8) {
            return s
        }
        return String(describing: value)
    }
}

let args = CommandLine.arguments
guard args.count >= 6 else {
    print("usage: browser-driver <url> <width> <height> <actions.json> <outdir>")
    exit(2)
}
let url = URL(string: args[1])!
let width = CGFloat(Double(args[2]) ?? 390)
let height = CGFloat(Double(args[3]) ?? 844)
let actionsData = try Data(contentsOf: URL(fileURLWithPath: args[4]))
let rawActions = try JSONSerialization.jsonObject(with: actionsData) as? [[String: Any]] ?? []
let actions = rawActions.map { Action(type: $0["type"] as? String ?? "", payload: $0) }
let outDir = URL(fileURLWithPath: args[5])
try? FileManager.default.createDirectory(at: outDir, withIntermediateDirectories: true)

let app = NSApplication.shared
app.setActivationPolicy(.prohibited)
let driver = Driver(url: url, width: width, height: height, actions: actions, outDir: outDir)
DispatchQueue.main.asyncAfter(deadline: .now() + 90) {
    print("GLOBAL TIMEOUT")
    driver.finish()
}
RunLoop.main.run()
