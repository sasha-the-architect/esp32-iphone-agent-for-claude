import Foundation
import UIKit

/// A phone of a private fleet, linked to its dashboard (ios/FLEET.md). Off until the phone is linked: the dashboard
/// shows a QR code for `iphoneagent://enroll?url=<dashboard base url>&token=<phone token>`, the iPhone's Camera
/// offers the link, and the app asks before it links (RootView). Linked, the app reads its model settings from
/// `<base>/api/v1/app/config`, tells the dashboard what it did at `<base>/api/v1/app/report`, and points the remote
/// debug log (RemoteLog) at `<base>/api/v1/applog`. The base URL is in UserDefaults and the token in the Keychain;
/// neither is part of SettingsBackup, like the remote debug log's own values.
struct FleetEnrollment: Equatable {
    /// The dashboard's base URL as text, https, without a slash at its end.
    var base: String
    var token: String

    var host: String { URLComponents(string: base)?.host ?? base }
    var configURL: URL? { URL(string: base + "/api/v1/app/config") }
    var reportURL: URL? { URL(string: base + "/api/v1/app/report") }
    /// The remote debug log's endpoint on this dashboard (RemoteLogConfig.url).
    var logURL: String { base + "/api/v1/applog" }

    /// `iphoneagent://enroll…`, valid or not (an invalid one is refused with a message, not passed on).
    static func isLink(_ url: URL) -> Bool {
        url.scheme?.lowercased() == "iphoneagent" && url.host == "enroll"
    }

    /// The link's dashboard and token, or nil: `url` and `token` once each, both valid.
    static func parse(_ url: URL) -> FleetEnrollment? {
        guard isLink(url), let items = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems else { return nil }
        func one(_ name: String) -> String? {
            let found = items.filter { $0.name == name }
            return found.count == 1 ? found[0].value : nil
        }
        guard let address = one("url"), let base = normalized(address),
              let token = one("token"), validToken(token) else { return nil }
        return FleetEnrollment(base: base, token: token)
    }

    /// A dashboard base URL: https only (as the remote debug log), a plain host name, no credentials, query or
    /// fragment. Returned without slashes at its end; nil if it is not one.
    static func normalized(_ text: String) -> String? {
        var out = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard let parts = URLComponents(string: out), parts.scheme?.lowercased() == "https",
              let host = parts.host, !host.isEmpty,
              host.allSatisfy({ $0.isASCII && ($0.isLetter || $0.isNumber || $0 == "." || $0 == "-") }),
              parts.user == nil, parts.password == nil, parts.query == nil, parts.fragment == nil,
              parts.url != nil else { return nil }
        while out.hasSuffix("/") { out.removeLast() }
        return out
    }

    /// 16 to 128 characters of A-Z, a-z, 0-9, _ and -.
    static func validToken(_ token: String) -> Bool {
        let bytes = Array(token.utf8)
        guard (16...128).contains(bytes.count) else { return false }
        return bytes.allSatisfy { c in
            (48...57).contains(c) || (65...90).contains(c) || (97...122).contains(c) || c == 95 || c == 45
        }
    }
}

/// The dashboard's answer to `GET <base>/api/v1/app/config`:
/// `{"device_id", "name", "dashboard", "log": {"url"}, "model": null | {"endpoint_id", "name", "base_url", "model",
/// "planner_model", "actor_model", "api_key", "extra_body", "version"}}`. `model` null changes nothing.
struct FleetConfig: Equatable {
    struct Model: Equatable {
        var endpointID: Int?
        var name: String
        var baseURL: String
        var model: String
        var plannerModel: String?
        var actorModel: String?
        var apiKey: String?
        /// Extra body as JSON object text ("{}" when the dashboard sends none).
        var extraBody: String
        /// Changes whenever the dashboard changes this setup: a version already applied is not applied again.
        var version: String

        /// What Settings takes (Settings.applyExternalModel); no key clears the key.
        var setup: ExternalModelSetup {
            ExternalModelSetup(baseURL: baseURL, model: model, plannerModel: plannerModel ?? "", actorModel: actorModel ?? "",
                               extraBody: extraBody, apiKey: apiKey ?? "")
        }

        /// "<name> · <model>", for the report and the log; never the key.
        var summary: String { name.isEmpty ? model : "\(name) · \(model)" }
    }

    enum Failure: Error, Equatable, CustomStringConvertible {
        case notJSON, model(String)
        var description: String {
            switch self {
            case .notJSON: return "the settings are not a JSON object"
            case .model(let what): return "model settings refused: \(what)"
            }
        }
    }

    var deviceID: String?
    var name: String?
    var dashboard: String?
    var logURL: String?
    var model: Model?

    static func decode(_ data: Data) throws -> FleetConfig {
        guard let d = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { throw Failure.notJSON }
        var config = FleetConfig(deviceID: d["device_id"] as? String, name: d["name"] as? String,
                                 dashboard: d["dashboard"] as? String,
                                 logURL: (d["log"] as? [String: Any])?["url"] as? String)
        guard let raw = d["model"], !(raw is NSNull) else { return config }
        guard let m = raw as? [String: Any] else { throw Failure.model("model is not an object") }
        func text(_ key: String) -> String? {
            guard let value = (m[key] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines), !value.isEmpty else { return nil }
            return value
        }
        guard let baseURL = text("base_url"), validEndpoint(baseURL) else {
            throw Failure.model("base_url is not an http or https address")
        }
        guard let model = text("model") else { throw Failure.model("no model") }
        // a version sent as a number counts too
        guard let version = text("version") ?? (m["version"] as? NSNumber)?.stringValue else { throw Failure.model("no version") }
        var extraBody = "{}"
        if let extra = m["extra_body"], !(extra is NSNull) {
            guard let object = extra as? [String: Any],
                  let json = try? JSONSerialization.data(withJSONObject: object, options: [.sortedKeys, .withoutEscapingSlashes]) else {
                throw Failure.model("extra_body is not a JSON object")
            }
            extraBody = String(decoding: json, as: UTF8.self)
        }
        config.model = Model(endpointID: (m["endpoint_id"] as? NSNumber)?.intValue, name: text("name") ?? "", baseURL: baseURL,
                             model: model, plannerModel: text("planner_model"), actorModel: text("actor_model"),
                             apiKey: text("api_key"), extraBody: extraBody, version: version)
        return config
    }

    /// A model endpoint as the Debug launch flags take it (ModelLaunchConfiguration): http or https (a model server
    /// may be on the local network), a host, no credentials, query or fragment.
    static func validEndpoint(_ text: String) -> Bool {
        guard let parts = URLComponents(string: text), let url = parts.url,
              ["http", "https"].contains(parts.scheme?.lowercased() ?? ""),
              let host = url.host, !host.isEmpty, !host.contains(where: { $0.isWhitespace }),
              parts.user == nil, parts.password == nil, parts.query == nil, parts.fragment == nil else { return false }
        return true
    }

    /// Apply the dashboard's model setup now? Only one that is there and whose version was not applied yet.
    static func shouldApply(_ model: Model?, applied: String?) -> Bool {
        guard let model else { return false }
        return model.version != applied
    }
}

@MainActor final class FleetLink: ObservableObject {
    static let shared = FleetLink()
    static let baseKey = "fleetBaseURL", appliedKey = "fleetAppliedVersion", fetchedKey = "fleetFetchedAt"
    static let tokenAccount = "fleet-token"
    static let timeout: TimeInterval = 8
    /// A run's start waits this long for the settings at most, then goes with what is stored.
    static let runWait: UInt64 = 2_000_000_000
    /// Coming back to the app asks at most this often; the same failure is reported at most every `errorGap`.
    static let foregroundGap = 60.0, errorGap = 600.0

    var transport: RemoteLogTransport = URLSessionRemoteLogTransport()
    /// An enrolment link waiting for the user's yes (RootView's alert).
    @Published var pending: FleetEnrollment?
    @Published private(set) var link: FleetEnrollment?
    @Published private(set) var fetchedAt: Date?
    @Published private(set) var fetching = false
    @Published private(set) var lastError: String?
    private weak var settings: Settings?
    private var busy: () -> Bool = { false }
    private var lastFetch = -Double.infinity
    private var lastErrorReport: (text: String, at: Double)?
    private var observer: NSObjectProtocol?

    init() {
        let defaults = UserDefaults.standard
        if let saved = defaults.string(forKey: Self.baseKey), let base = FleetEnrollment.normalized(saved),
           let token = Keychain.get(Self.tokenAccount), FleetEnrollment.validToken(token) {
            link = FleetEnrollment(base: base, token: token)
        }
        let fetched = defaults.double(forKey: Self.fetchedKey)
        if fetched > 0 { fetchedAt = Date(timeIntervalSince1970: fetched) }
    }

    /// Once at launch (AppModel): fetches the settings now and whenever the app comes back to the front.
    /// busy: a run is starting or going; its model is not changed under it.
    func start(settings: Settings, busy: @escaping () -> Bool) {
        self.settings = settings
        self.busy = busy
        guard observer == nil else { return }
        observer = NotificationCenter.default.addObserver(forName: UIApplication.willEnterForegroundNotification, object: nil,
                                                          queue: .main) { [weak self] _ in
            MainActor.assumeIsolated { self?.cameToFront() }
        }
        Task { await refresh() }
    }

    private func cameToFront() {
        guard link != nil, now() - lastFetch >= Self.foregroundGap else { return }
        Task { await refresh() }
    }

    /// An opened `iphoneagent://enroll` link: kept for the user's yes. False: the link is not valid.
    func offer(_ url: URL) -> Bool {
        guard let found = FleetEnrollment.parse(url) else {
            DebugLog.write("fleet: enrolment link refused (not https, or no valid token)")
            return false
        }
        DebugLog.write("fleet: enrolment link for \(found.host): asking")
        pending = found
        return true
    }

    /// The user said Link: store the dashboard and token, point the remote debug log at it, say so, fetch the settings.
    func enroll(_ offer: FleetEnrollment) {
        pending = nil
        let defaults = UserDefaults.standard
        defaults.set(offer.base, forKey: Self.baseKey)
        defaults.removeObject(forKey: Self.appliedKey)  // this dashboard's model setup is applied anew
        defaults.removeObject(forKey: Self.fetchedKey)
        Keychain.set(offer.token, for: Self.tokenAccount)
        link = offer
        fetchedAt = nil
        lastError = nil
        lastErrorReport = nil
        RemoteLogConfig(url: offer.logURL, token: offer.token).save()  // RemoteLog's next poll (30 s) uses it
        DebugLog.write("fleet: linked to \(offer.host)")
        report(offer, kind: "enrolled", detail: "\(AppName.current) \(RunEnd.appVersion)")
        Task { await refresh() }
    }

    /// Forget the dashboard. The remote debug log goes off too if it still points there. The model settings stay.
    func unlink() {
        guard let old = link else { return }
        if RemoteLogConfig.load().url.hasPrefix(old.base + "/") { RemoteLogConfig().save() }
        let defaults = UserDefaults.standard
        for key in [Self.baseKey, Self.appliedKey, Self.fetchedKey] { defaults.removeObject(forKey: key) }
        Keychain.set("", for: Self.tokenAccount)  // an empty value removes it
        link = nil
        fetchedAt = nil
        lastError = nil
        lastErrorReport = nil
        DebugLog.write("fleet: unlinked from \(old.host)")
    }

    /// Just before a run: the dashboard's settings if they come within `runWait`, else what is stored. Never throws,
    /// never waits longer; not linked, it returns at once.
    func refreshBeforeRun() async {
        guard link != nil, !fetching else { return }
        let work = Task { await self.refresh(beforeRun: true) }
        let limit = Task {
            try? await Task.sleep(nanoseconds: Self.runWait)
            work.cancel()  // ends the request; nothing is reported for it
        }
        await work.value
        limit.cancel()
    }

    /// Fetch the settings and apply a model setup whose version is new (force: also the one already applied, for
    /// Settings › Fleet › Fetch settings now). Not while a run starts or goes, unless this is that run's own fetch.
    func refresh(force: Bool = false, beforeRun: Bool = false) async {
        guard let link, let settings, !fetching, beforeRun || !busy() else { return }
        fetching = true
        lastFetch = now()
        defer { fetching = false }
        do {
            let config = try await fetch(link)
            guard self.link == link else {  // unlinked, or linked to another dashboard, meanwhile
                Task { await self.refresh() }
                return
            }
            let defaults = UserDefaults.standard
            fetchedAt = Date()
            defaults.set(Date().timeIntervalSince1970, forKey: Self.fetchedKey)
            lastError = nil
            let applied = force ? nil : defaults.string(forKey: Self.appliedKey)
            guard let model = config.model, FleetConfig.shouldApply(model, applied: applied) else { return }
            guard beforeRun || !busy() else { return }  // a run began meanwhile: its own fetch, or the next one
            settings.applyExternalModel(model.setup)
            defaults.set(model.version, forKey: Self.appliedKey)
            DebugLog.write("fleet: model settings applied: \(model.summary) (version \(model.version))")
            report(link, kind: "config_applied", detail: model.summary)
        } catch {
            if Task.isCancelled || error is CancellationError || (error as? URLError)?.code == .cancelled { return }
            let reason = Self.reason(error, secrets: [link.token])
            lastError = reason
            if let last = lastErrorReport, last.text == reason, now() - last.at < Self.errorGap { return }
            lastErrorReport = (reason, now())
            DebugLog.write("fleet: settings not fetched or applied: \(reason)")
            report(link, kind: "config_error", detail: reason)
        }
    }

    private enum Failure: Error, CustomStringConvertible {
        case address, status(Int)
        var description: String {
            switch self {
            case .address: return "the dashboard address is not valid"
            case .status(let code): return "HTTP \(code)"
            }
        }
    }

    /// A short reason for the report and the log, secrets and key-shaped text removed (RemoteLogRedaction).
    static func reason(_ error: Error, secrets: [String]) -> String {
        let text: String
        if let failure = error as? Failure {
            text = failure.description
        } else if let failure = error as? FleetConfig.Failure {
            text = failure.description
        } else if let failure = error as? URLError {
            text = "network: \(failure.localizedDescription)"
        } else {
            text = error.localizedDescription
        }
        return String(RemoteLogRedaction.clean(text, secrets: secrets).prefix(120))
    }

    private func fetch(_ link: FleetEnrollment) async throws -> FleetConfig {
        guard let url = link.configURL else { throw Failure.address }
        var request = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: Self.timeout)
        request.setValue("Bearer " + link.token, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Accept")
        let (data, status) = try await transport.send(request)
        guard status == 200 else { throw Failure.status(status) }
        return try FleetConfig.decode(data)
    }

    /// `POST <base>/api/v1/app/report {"kind", "detail"}`: sent on its own, never waited for; a failure is only logged.
    private func report(_ link: FleetEnrollment, kind: String, detail: String) {
        guard let url = link.reportURL,
              let body = try? JSONSerialization.data(withJSONObject: ["kind": kind, "detail": String(detail.prefix(160))]) else { return }
        var request = URLRequest(url: url, timeoutInterval: Self.timeout)
        request.httpMethod = "POST"
        request.httpBody = body
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.setValue("Bearer " + link.token, forHTTPHeaderField: "Authorization")
        let transport = transport
        Task {
            do {
                let (_, status) = try await transport.send(request)
                if !(200..<300).contains(status) { DebugLog.write("fleet: report \(kind) failed: HTTP \(status)") }
            } catch {
                DebugLog.write("fleet: report \(kind) failed: \(Self.reason(error, secrets: [link.token]))")
            }
        }
    }
}
