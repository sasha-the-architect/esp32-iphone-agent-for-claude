import XCTest
@testable import IPhoneAgent

/// A fleet phone (FleetLink): the enrolment link, the dashboard's settings, when they are applied, and the reason
/// code a finished run sends to the board (StopWatchUI.reasonCode).
@MainActor final class FleetTests: XCTestCase {
    private let token = "phone-token_0123456789"

    private func link(_ query: String) -> URL { URL(string: "iphoneagent://enroll?" + query)! }

    // MARK: - The enrolment link

    func testEnrolLinkGivesTheDashboardAndToken() throws {
        let plain = try XCTUnwrap(FleetEnrollment.parse(link("url=https://fleet.example&token=\(token)")))
        XCTAssertEqual(plain, FleetEnrollment(base: "https://fleet.example", token: token))
        XCTAssertEqual(plain.host, "fleet.example")
        XCTAssertEqual(plain.configURL?.absoluteString, "https://fleet.example/api/v1/app/config")
        XCTAssertEqual(plain.reportURL?.absoluteString, "https://fleet.example/api/v1/app/report")
        XCTAssertEqual(plain.logURL, "https://fleet.example/api/v1/applog")
        // percent-encoded as a QR code carries it, with a port, a path and a slash at the end
        let encoded = try XCTUnwrap(FleetEnrollment.parse(link("token=\(token)&url=https%3A%2F%2Ffleet.example%3A8443%2Fdash%2F")))
        XCTAssertEqual(encoded.base, "https://fleet.example:8443/dash")
        XCTAssertEqual(encoded.host, "fleet.example")
        XCTAssertEqual(encoded.logURL, "https://fleet.example:8443/dash/api/v1/applog")
    }

    func testEnrolLinkIsRefusedWhenNotSafe() {
        let ok = "url=https://fleet.example&token=\(token)"
        XCTAssertNotNil(FleetEnrollment.parse(link(ok)))
        let bad: [String] = [
            "url=http://fleet.example&token=\(token)",              // not https
            "url=http://192.168.1.10&token=\(token)",               // not https, also on the local network
            "url=fleet.example&token=\(token)",                     // no scheme
            "url=https://&token=\(token)",                          // no host
            "url=https://user:pw@fleet.example&token=\(token)",     // credentials
            "url=https://user@fleet.example&token=\(token)",
            "url=https://fleet.example/?next=1&token=\(token)".replacingOccurrences(of: "?next", with: "%3Fnext"),  // a query
            "url=https://fleet.example%23part&token=\(token)",      // a fragment
            "url=https://fleet.example&token=short",                // token under 16 characters
            "url=https://fleet.example&token=" + String(repeating: "a", count: 129),
            "url=https://fleet.example&token=has%20space-0123456789",
            "url=https://fleet.example&token=slash/0123456789abcdef",
            "url=https://fleet.example",                            // no token
            "token=\(token)",                                       // no address
            ok + "&token=\(token)x",                                // two tokens
            ok + "&url=https://other.example",                      // two addresses
        ]
        for query in bad { XCTAssertNil(FleetEnrollment.parse(link(query)), query) }
        XCTAssertNil(FleetEnrollment.parse(URL(string: "iphoneagent://run?" + ok)!), "another command")
        XCTAssertNil(FleetEnrollment.parse(URL(string: "https://enroll?" + ok)!), "another scheme")
        XCTAssertTrue(FleetEnrollment.isLink(link("url=http://fleet.example")), "still an enrolment link: refused, not passed on")
        XCTAssertFalse(FleetEnrollment.isLink(URL(string: "iphoneagent://run?task=x")!))
    }

    func testTokenLengthAndLetters() {
        XCTAssertTrue(FleetEnrollment.validToken(String(repeating: "a", count: 16)))
        XCTAssertTrue(FleetEnrollment.validToken(String(repeating: "Z", count: 128)))
        XCTAssertTrue(FleetEnrollment.validToken("AZaz09_-AZaz09_-"))
        XCTAssertFalse(FleetEnrollment.validToken(String(repeating: "a", count: 15)))
        XCTAssertFalse(FleetEnrollment.validToken(String(repeating: "a", count: 129)))
        XCTAssertFalse(FleetEnrollment.validToken("abcdefghijklmno."))
        XCTAssertFalse(FleetEnrollment.validToken("abcdefghijklmnoé"))
        XCTAssertFalse(FleetEnrollment.validToken(""))
    }

    // MARK: - The dashboard's settings

    func testConfigWithAModelDecodes() throws {
        let json = #"""
        {"device_id": "d-17", "name": "Phone 17", "dashboard": "https://fleet.example",
         "log": {"url": "https://fleet.example/api/v1/applog"},
         "model": {"endpoint_id": 3, "name": "Main", "base_url": "https://llm.example/v1", "model": "vision-large",
                   "planner_model": "planner-x", "actor_model": null, "api_key": "sk-test-0123456789",
                   "extra_body": {"reasoning": {"effort": "low"}, "a": 1}, "version": "abc123"}}
        """#
        let config = try FleetConfig.decode(Data(json.utf8))
        XCTAssertEqual(config.deviceID, "d-17")
        XCTAssertEqual(config.name, "Phone 17")
        XCTAssertEqual(config.dashboard, "https://fleet.example")
        XCTAssertEqual(config.logURL, "https://fleet.example/api/v1/applog")
        let model = try XCTUnwrap(config.model)
        XCTAssertEqual(model.endpointID, 3)
        XCTAssertEqual(model.name, "Main")
        XCTAssertEqual(model.baseURL, "https://llm.example/v1")
        XCTAssertEqual(model.model, "vision-large")
        XCTAssertEqual(model.plannerModel, "planner-x")
        XCTAssertNil(model.actorModel)
        XCTAssertEqual(model.apiKey, "sk-test-0123456789")
        XCTAssertEqual(model.extraBody, #"{"a":1,"reasoning":{"effort":"low"}}"#)
        XCTAssertEqual(model.version, "abc123")
        XCTAssertEqual(model.summary, "Main · vision-large")
        XCTAssertFalse(model.summary.contains("sk-test"))
        XCTAssertEqual(model.setup, ExternalModelSetup(baseURL: "https://llm.example/v1", model: "vision-large",
                                                       plannerModel: "planner-x", actorModel: "",
                                                       extraBody: #"{"a":1,"reasoning":{"effort":"low"}}"#,
                                                       apiKey: "sk-test-0123456789"))
    }

    func testConfigWithoutAModelChangesNothing() throws {
        let json = #"{"device_id": "d-17", "name": "Phone 17", "dashboard": "https://fleet.example", "log": {"url": "https://fleet.example/api/v1/applog"}, "model": null}"#
        let config = try FleetConfig.decode(Data(json.utf8))
        XCTAssertNil(config.model)
        XCTAssertEqual(config.deviceID, "d-17")
        XCTAssertFalse(FleetConfig.shouldApply(config.model, applied: nil))
        XCTAssertNil(try FleetConfig.decode(Data(#"{"device_id": "d-17"}"#.utf8)).model, "no model key at all")
    }

    func testNullsInAModelAreItsDefaults() throws {
        let json = #"""
        {"model": {"endpoint_id": 3, "name": "Local", "base_url": "http://192.168.1.20:8000/v1", "model": "vision",
                   "planner_model": null, "actor_model": null, "api_key": null, "extra_body": {}, "version": "v2"}}
        """#
        let model = try XCTUnwrap(FleetConfig.decode(Data(json.utf8)).model)
        XCTAssertNil(model.plannerModel)
        XCTAssertNil(model.actorModel)
        XCTAssertNil(model.apiKey)
        XCTAssertEqual(model.extraBody, "{}")
        XCTAssertEqual(model.setup, ExternalModelSetup(baseURL: "http://192.168.1.20:8000/v1", model: "vision"),
                       "no key clears the key, no role models, an empty extra body")
        let bare = #"{"model": {"base_url": "https://llm.example/v1", "model": "vision", "extra_body": null, "version": 7}}"#
        let second = try XCTUnwrap(FleetConfig.decode(Data(bare.utf8)).model)
        XCTAssertEqual(second.extraBody, "{}")
        XCTAssertEqual(second.version, "7")
        XCTAssertEqual(second.name, "")
        XCTAssertEqual(second.summary, "vision")
        XCTAssertNil(second.endpointID)
    }

    func testABadConfigIsRefusedWhole() {
        XCTAssertThrowsError(try FleetConfig.decode(Data("not json".utf8))) { XCTAssertEqual($0 as? FleetConfig.Failure, .notJSON) }
        XCTAssertThrowsError(try FleetConfig.decode(Data("[]".utf8)))
        let bad = [
            #"{"model": "vision"}"#,
            #"{"model": {"model": "vision", "version": "a"}}"#,                                              // no address
            #"{"model": {"base_url": "ftp://llm.example", "model": "vision", "version": "a"}}"#,
            #"{"model": {"base_url": "https://user:pw@llm.example/v1", "model": "vision", "version": "a"}}"#,
            #"{"model": {"base_url": "https://llm.example/v1?x=1", "model": "vision", "version": "a"}}"#,
            #"{"model": {"base_url": "https://llm.example/v1", "model": " ", "version": "a"}}"#,               // no model
            #"{"model": {"base_url": "https://llm.example/v1", "model": "vision"}}"#,                         // no version
            #"{"model": {"base_url": "https://llm.example/v1", "model": "vision", "version": "a", "extra_body": [1]}}"#,
            #"{"model": {"base_url": "https://llm.example/v1", "model": "vision", "version": "a", "extra_body": "x"}}"#,
        ]
        for json in bad {
            XCTAssertThrowsError(try FleetConfig.decode(Data(json.utf8)), json) { error in
                guard case .model? = error as? FleetConfig.Failure else { return XCTFail("\(error)") }
            }
        }
    }

    func testAModelIsAppliedOncePerVersion() throws {
        let json = #"{"model": {"base_url": "https://llm.example/v1", "model": "vision", "version": "abc123"}}"#
        let model = try XCTUnwrap(FleetConfig.decode(Data(json.utf8)).model)
        XCTAssertTrue(FleetConfig.shouldApply(model, applied: nil), "never applied")
        XCTAssertTrue(FleetConfig.shouldApply(model, applied: "abc122"), "another version")
        XCTAssertFalse(FleetConfig.shouldApply(model, applied: "abc123"), "this version is already applied")
        XCTAssertFalse(FleetConfig.shouldApply(nil, applied: nil))
        XCTAssertFalse(FleetConfig.shouldApply(nil, applied: "abc123"))
    }

    /// The dashboard's setup goes through the same function as the Debug launch flags.
    func testADashboardSetupReplacesTheModelSettings() throws {
        let name = "fleet-apply-test-" + UUID().uuidString
        let defaults = UserDefaults(suiteName: name)!
        defer { defaults.removePersistentDomain(forName: name) }
        let keychain = InMemoryKeychain()
        let settings = Settings(defaults: defaults, info: [:], keychain: keychain)
        settings.selectProvider(.openRouter)
        settings.apiKey = "old-cloud-api-key"
        settings.tokenParam = "max_completion_tokens"
        settings.applyExternalModel(ExternalModelSetup(baseURL: "https://llm.example/v1", model: "vision-large",
                                                       plannerModel: "planner-x", extraBody: #"{"a":1}"#, apiKey: "sk-new-0123456789"))
        XCTAssertEqual(settings.provider, .others)
        XCTAssertEqual(settings.baseURL, "https://llm.example/v1")
        XCTAssertEqual(settings.model, "vision-large")
        XCTAssertEqual(settings.plannerModel, "planner-x")
        XCTAssertEqual(settings.actorModel, "")
        XCTAssertEqual(settings.tokenParam, "auto")
        XCTAssertEqual(settings.extra["a"] as? Int, 1)
        XCTAssertEqual(settings.apiKey, "sk-new-0123456789")
        // the same endpoint again without a key: the key goes
        settings.applyExternalModel(ExternalModelSetup(baseURL: "https://llm.example/v1", model: "vision-large"))
        XCTAssertEqual(settings.apiKey, "")
        XCTAssertEqual(settings.plannerModel, "")
        XCTAssertEqual(settings.extraBody, "{}")
        let reloaded = Settings(defaults: defaults, info: [:], keychain: keychain)
        XCTAssertEqual(reloaded.provider, .others)
        XCTAssertEqual(reloaded.baseURL, "https://llm.example/v1")
        XCTAssertEqual(reloaded.currentModel, "vision-large")
        XCTAssertEqual(reloaded.apiKey, "")
    }

    func testFleetBuildFlagReadsYesOnly() {
        XCTAssertTrue(FleetBuild.parse("YES"))
        XCTAssertTrue(FleetBuild.parse(true))
        XCTAssertFalse(FleetBuild.parse("NO"))
        XCTAssertFalse(FleetBuild.parse(""))
        XCTAssertFalse(FleetBuild.parse("$(IA_FLEET_BUILD)"))
        XCTAssertFalse(FleetBuild.parse(nil))
    }

    // MARK: - The reason code for the board

    private func end(_ reason: RunEnd.Reason) -> RunEnd { RunEnd(reason: reason, stage: .running) }

    func testAFinishedRunsReasonCode() {
        XCTAssertEqual(StopWatchUI.reasonCode(end(.done)), "ok")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.userStop)), "stopped")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.helpStop)), "stopped")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.modelFail)), "goal_not_reached")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.stepLimit)), "goal_not_reached")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.stall)), "goal_not_reached")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.stall), why: TouchCheck.reason), "pointer", "gestures never reached the iPhone")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.boardLost)), "pointer")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.blindMirroring)), "screen_lost")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.leaseLost)), "model_refused")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.appRestart)), "other")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.other)), "other")
    }

    func testAModelFailuresReasonCode() {
        XCTAssertEqual(StopWatchUI.reasonCode(end(.modelError)), "model_unreachable", "no kind known")
        for kind in ["network", "provider", "http_5xx"] {
            XCTAssertEqual(StopWatchUI.reasonCode(end(.failErrors), modelKind: kind), "model_unreachable", kind)
        }
        for kind in ["http_4xx", "http_429", "content_filter", "rate_limit_day", "chatgpt_signed_out"] {
            XCTAssertEqual(StopWatchUI.reasonCode(end(.modelError), modelKind: kind), "model_refused", kind)
        }
        XCTAssertEqual(StopWatchUI.reasonCode(end(.failErrors), modelKind: "timeout"), "timeout")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.failErrors), modelKind: "other"), "other")
        XCTAssertEqual(StopWatchUI.reasonCode(end(.done), modelKind: "http_4xx"), "ok", "an earlier hiccup does not change a done run")
        // the kinds ModelRequestFailure gives
        XCTAssertEqual(StopWatchUI.modelReasonCode(ModelRequestFailure.kind(URLError(.notConnectedToInternet))), "model_unreachable")
        XCTAssertEqual(StopWatchUI.modelReasonCode(ModelRequestFailure.kind(URLError(.timedOut))), "timeout")
        XCTAssertEqual(StopWatchUI.modelReasonCode(ModelRequestFailure.kind(LLMError(message: "no", status: 401))), "model_refused")
        XCTAssertEqual(StopWatchUI.modelReasonCode(ModelRequestFailure.kind(LLMError(message: "no", status: 429))), "model_refused")
        XCTAssertEqual(StopWatchUI.modelReasonCode(ModelRequestFailure.kind(LLMError(message: "no", status: 503))), "model_unreachable")
        XCTAssertEqual(StopWatchUI.modelReasonCode(ModelRequestFailure.kind(LLMError(message: "no", status: 500, kind: "content_filter"))),
                       "model_refused")
    }

    func testAFailedStartsReasonCode() {
        func start(_ kind: String?, _ reason: RunEnd.Reason = .startFailed) -> String {
            var end = RunEnd(reason: reason, stage: .startup)
            end.error = kind
            return StopWatchUI.reasonCode(end)
        }
        XCTAssertEqual(start(nil, .userStop), "stopped", "cancelled while starting")
        XCTAssertEqual(start("cancelled"), "stopped")
        for kind in ["board_lost", "usb_off", "input_elsewhere", "on_screen"] { XCTAssertEqual(start(kind), "pointer", kind) }
        for kind in ["mirroring_off", "no_frame"] { XCTAssertEqual(start(kind), "screen_lost", kind) }
        XCTAssertEqual(start("timeout"), "timeout")
        XCTAssertEqual(start("busy"), "model_refused")
        XCTAssertEqual(start("other"), "start_failed")
        XCTAssertEqual(start(nil), "start_failed")
    }

    /// Every code is one of the ten the board and the dashboard know.
    func testReasonCodesAreAClosedList() {
        let known: Set<String> = ["ok", "stopped", "goal_not_reached", "model_unreachable", "model_refused", "screen_lost",
                                  "pointer", "timeout", "start_failed", "other"]
        let reasons: [RunEnd.Reason] = [.done, .userStop, .helpStop, .failErrors, .stall, .stepLimit, .modelFail, .modelError,
                                        .blindMirroring, .boardLost, .leaseLost, .startFailed, .other, .appRestart]
        for reason in reasons {
            for kind in [nil, "timeout", "network", "http_4xx", "something_new"] as [String?] {
                var run = end(reason)
                run.error = kind
                XCTAssertTrue(known.contains(StopWatchUI.reasonCode(run, modelKind: kind)), "\(reason) \(kind ?? "-")")
            }
        }
    }

    // MARK: - The `ui` line

    private func json(_ line: String) throws -> [String: Any] {
        let body = try XCTUnwrap(line.split(separator: " ", maxSplits: 1).last)
        return try XCTUnwrap(JSONSerialization.jsonObject(with: Data(body.utf8)) as? [String: Any])
    }

    func testOnlyAFinishedLineCarriesTheReason() throws {
        var state = StopWatchUI.State(mood: .failure, step: 4, limit: 300, line: "Gave up: the screen did not change", phase: .running)
        let running = try XCTUnwrap(StopWatchUI.command(.show(state), reason: "goal_not_reached")).0
        XCTAssertNil(try json(running)["r"], "a run that is still going")
        state.finished = true
        let finished = try XCTUnwrap(StopWatchUI.command(.show(state), reason: "goal_not_reached")).0
        XCTAssertEqual(try json(finished)["r"] as? String, "goal_not_reached")
        XCTAssertEqual(try json(finished)["t"] as? String, "Gave up: the screen did not change", "the text stays")
        XCTAssertNil(try json(try XCTUnwrap(StopWatchUI.command(.show(state))).0)["r"], "no reason: the key is left out")
        XCTAssertNil(try json(try XCTUnwrap(StopWatchUI.command(.show(StopWatchUI.idle), reason: "ok")).0)["r"])
        // without a reason the line is what it was before the key existed
        let before = try XCTUnwrap(StopWatchUI.command(.show(state), at: Date(timeIntervalSince1970: 1_790_000_000))).0
        XCTAssertFalse(before.contains(#""r""#))
    }

    func testTheReasonStaysWithinTheLine() throws {
        var state = StopWatchUI.State(mood: .failure, step: 4, limit: 300, line: String(repeating: "点开设置", count: 30), phase: .running)
        state.finished = true
        let (line, _) = try XCTUnwrap(StopWatchUI.command(.show(state), reason: "model_unreachable"))
        XCTAssertLessThanOrEqual(line.utf8.count, StopWatchUI.maxLine)
        XCTAssertEqual(try json(line)["r"] as? String, "model_unreachable", "the text gets shorter first")
        let (short, _) = try XCTUnwrap(StopWatchUI.command(.show(state), max: 150, reason: "model_unreachable"))
        XCTAssertLessThanOrEqual(short.utf8.count, 150)
    }
}
