import UIKit
import WebKit

/// Zeigt die NOVA-Web-App im Vollbild. Lädt immer die aktuelle Version von GitHub Pages,
/// ohne Internet die mitgelieferte Kopie.
final class WebViewController: UIViewController, WKNavigationDelegate, WKUIDelegate {
    static let remoteURL = URL(string: "https://maximjarosch421-boop.github.io/nova/")!

    /// Nur die eigene NOVA-Seite (oder die mitgelieferte Kopie) darf Bluetooth und Mikrofon benutzen.
    /// Andere Seiten unter maximjarosch421-boop.github.io (z. B. andere Projekte) zählen NICHT dazu.
    static func isTrusted(_ url: URL?) -> Bool {
        guard let url else { return false }
        if url.isFileURL { return url.path.hasPrefix(Bundle.main.bundlePath) }
        let base = remoteURL.path.hasSuffix("/") ? String(remoteURL.path.dropLast()) : remoteURL.path
        return url.scheme == "https" && url.host == remoteURL.host && url.port == nil
            && (url.path == base || url.path.hasPrefix(base + "/"))
    }
    static func isTrusted(_ origin: WKSecurityOrigin) -> Bool {
        if origin.protocol == "file" { return true }
        return origin.protocol == "https" && origin.host == remoteURL.host && origin.port == 0
    }

    private var web: WKWebView!
    private var bridge: BLEBridge!
    private var loadedFallback = false

    override var preferredStatusBarStyle: UIStatusBarStyle { .lightContent }
    override var prefersHomeIndicatorAutoHidden: Bool { true }

    override func loadView() {
        let cfg = WKWebViewConfiguration()
        cfg.allowsInlineMediaPlayback = true
        cfg.mediaTypesRequiringUserActionForPlayback = []
        cfg.websiteDataStore = .default()

        let ucc = WKUserContentController()
        if let url = Bundle.main.url(forResource: "bridge", withExtension: "js"),
           let src = try? String(contentsOf: url, encoding: .utf8) {
            ucc.addUserScript(WKUserScript(source: src, injectionTime: .atDocumentStart, forMainFrameOnly: true))
        }
        cfg.userContentController = ucc

        web = WKWebView(frame: .zero, configuration: cfg)
        web.isOpaque = false
        web.backgroundColor = UIColor(red: 0.02, green: 0.024, blue: 0.031, alpha: 1)
        web.scrollView.backgroundColor = web.backgroundColor
        web.scrollView.contentInsetAdjustmentBehavior = .never
        web.scrollView.bounces = false
        web.scrollView.minimumZoomScale = 1
        web.scrollView.maximumZoomScale = 1
        web.allowsBackForwardNavigationGestures = false
        web.navigationDelegate = self
        web.uiDelegate = self
        #if DEBUG
        if #available(iOS 16.4, *) { web.isInspectable = true }
        #endif
        web.customUserAgent = nil
        view = web

        bridge = BLEBridge(webView: web, presenter: self)
        ucc.add(bridge, name: "nova")
    }

    /// Kurzbefehl-Links: nova://licht?m=3 (Modus) und nova://strasse?an=1 / ?an=0 / ohne an = umschalten (Straßen-Sperre)
    private var pendingJS: String?
    func open(shortcut url: URL) {
        guard url.scheme == "nova" else { return }
        let items = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems ?? []
        let q: (String) -> String? = { k in items.first(where: { $0.name == k })?.value }
        var js: String?
        if url.host == "strasse" || url.host == "street" {
            let v = q("an").flatMap(Int.init) ?? 2
            guard (0...2).contains(v) else { return }
            js = "window.novaStreet&&window.novaStreet(\(v))"
        } else if let m = q("m").flatMap(Int.init), (0...15).contains(m) {
            js = "window.novaShortcut&&window.novaShortcut(\(m))"
        }
        guard let js else { return }
        if web?.url != nil, !web.isLoading {
            web.evaluateJavaScript(js, completionHandler: nil)
        } else { pendingJS = js }
    }
    // Uhrzeit/Akku oben und Home-Balken unten freihalten: Abstände an die Seite geben,
    // weil env(safe-area-inset-*) in der App-Hülle 0 liefern kann.
    private var lastInsets = UIEdgeInsets(top: -1, left: 0, bottom: 0, right: 0)
    private func pushInsets(force: Bool = false) {
        let i = view.safeAreaInsets
        guard force || i != lastInsets else { return }
        lastInsets = i
        let js = "document.documentElement.style.setProperty('--sat','\(Int(i.top))px');document.documentElement.style.setProperty('--sab','\(Int(i.bottom))px');"
        web?.evaluateJavaScript(js, completionHandler: nil)
    }
    override func viewSafeAreaInsetsDidChange() { super.viewSafeAreaInsetsDidChange(); pushInsets() }
    override func viewDidLayoutSubviews() { super.viewDidLayoutSubviews(); pushInsets() }

    func webView(_ webView: WKWebView, didCommit navigation: WKNavigation!) { pushInsets(force: true) }
    func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
        pushInsets(force: true)
        webView.scrollView.pinchGestureRecognizer?.isEnabled = false   // kein Zoomen
        if let js = pendingJS {
            pendingJS = nil
            // kurz warten, bis die Seite ihre Funktionen angelegt hat
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) { webView.evaluateJavaScript(js, completionHandler: nil) }
        }
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        var req = URLRequest(url: Self.remoteURL)
        req.cachePolicy = .reloadRevalidatingCacheData
        req.timeoutInterval = 8
        web.load(req)
    }

    // MARK: Offline-Fallback
    private func loadFallback() {
        guard !loadedFallback, let url = Bundle.main.url(forResource: "index", withExtension: "html") else { return }
        loadedFallback = true
        web.loadFileURL(url, allowingReadAccessTo: url.deletingLastPathComponent())
    }
    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) { loadFallback() }
    func webView(_ webView: WKWebView, didFail navigation: WKNavigation!, withError error: Error) { loadFallback() }

    // Nur die NOVA-Seite bleibt in der App, alles andere (z. B. Apple Karten) öffnet außerhalb
    func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
                 decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        guard let url = action.request.url else { return decisionHandler(.cancel) }
        if url.scheme == "about" || url.scheme == "data" || url.scheme == "blob" { return decisionHandler(.allow) }
        if Self.isTrusted(url) { return decisionHandler(.allow) }
        if let s = url.scheme, ["http", "https", "maps", "tel", "mailto"].contains(s) { UIApplication.shared.open(url) }
        decisionHandler(.cancel)
    }
    func webView(_ webView: WKWebView, createWebViewWith configuration: WKWebViewConfiguration,
                 for action: WKNavigationAction, windowFeatures: WKWindowFeatures) -> WKWebView? {
        if let url = action.request.url, let s = url.scheme, ["http", "https", "maps"].contains(s) { UIApplication.shared.open(url) }
        return nil
    }

    // Mikrofon für den Musik-Modus ohne extra Nachfrage der Webseite
    @available(iOS 15.0, *)
    func webView(_ webView: WKWebView, requestMediaCapturePermissionFor origin: WKSecurityOrigin,
                 initiatedByFrame frame: WKFrameInfo, type: WKMediaCaptureType,
                 decisionHandler: @escaping (WKPermissionDecision) -> Void) {
        decisionHandler(frame.isMainFrame && Self.isTrusted(origin) && type == .microphone ? .grant : .deny)
    }

    // alert / confirm / prompt
    func webView(_ webView: WKWebView, runJavaScriptAlertPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping () -> Void) {
        let a = UIAlertController(title: nil, message: message, preferredStyle: .alert)
        a.addAction(UIAlertAction(title: "OK", style: .default) { _ in completionHandler() })
        present(a, animated: true)
    }
    func webView(_ webView: WKWebView, runJavaScriptConfirmPanelWithMessage message: String,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (Bool) -> Void) {
        let a = UIAlertController(title: nil, message: message, preferredStyle: .alert)
        a.addAction(UIAlertAction(title: "Abbrechen", style: .cancel) { _ in completionHandler(false) })
        a.addAction(UIAlertAction(title: "OK", style: .default) { _ in completionHandler(true) })
        present(a, animated: true)
    }
    func webView(_ webView: WKWebView, runJavaScriptTextInputPanelWithPrompt prompt: String, defaultText: String?,
                 initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (String?) -> Void) {
        let a = UIAlertController(title: nil, message: prompt, preferredStyle: .alert)
        a.addTextField { $0.text = defaultText }
        a.addAction(UIAlertAction(title: "Abbrechen", style: .cancel) { _ in completionHandler(nil) })
        a.addAction(UIAlertAction(title: "OK", style: .default) { _ in completionHandler(a.textFields?.first?.text) })
        present(a, animated: true)
    }
}
