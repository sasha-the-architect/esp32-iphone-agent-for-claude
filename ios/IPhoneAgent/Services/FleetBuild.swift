import Foundation

/// A build for a phone of a private fleet run from one's own dashboard (`IA_FLEET_BUILD = YES` in
/// Config/Local.xcconfig, ios/FLEET.md): the app does not look for its own update on the App Store and does not
/// offer or look for board firmware (the dashboard updates the boards). Nothing else differs; linking a phone to a
/// dashboard (FleetLink) works in every build.
enum FleetBuild {
    /// Read once from the Info.plist (`IAFleetBuild`, the text YES or NO like `IAStoreBuild`; a Boolean also counts).
    static let enabled: Bool = parse(Bundle.main.object(forInfoDictionaryKey: "IAFleetBuild"))

    static func parse(_ value: Any?) -> Bool {
        if let flag = value as? Bool { return flag }
        guard let text = value as? String else { return false }
        return ["yes", "true", "1"].contains(text.trimmingCharacters(in: .whitespaces).lowercased())
    }
}
