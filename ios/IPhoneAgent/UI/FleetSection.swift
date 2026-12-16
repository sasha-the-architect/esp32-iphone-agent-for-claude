import SwiftUI

/// Settings › Fleet: the dashboard this iPhone is linked to (FleetLink), when its settings were last fetched, and
/// Unlink. Shown once the phone is linked, and in a fleet build (FleetBuild) before that, to say how to link it.
/// English only, like the other operator tools (Settings › Developer).
struct FleetSection: View {
    @ObservedObject var fleet = FleetLink.shared
    @State private var askUnlink = false

    var body: some View {
        if let link = fleet.link {
            HeaderSection {
                row("Dashboard", link.host)
                row("Settings fetched", fleet.fetchedAt.map { $0.formatted(date: .abbreviated, time: .shortened) } ?? "Not yet")
                if let error = fleet.lastError {
                    Text(verbatim: error).font(.footnote).foregroundStyle(.orange)
                }
                Button { Task { await fleet.refresh(force: true) } } label: {
                    Text(verbatim: fleet.fetching ? "Fetching…" : "Fetch settings now")
                }
                .disabled(fleet.fetching)
                Button(role: .destructive) { askUnlink = true } label: { Text(verbatim: "Unlink") }
                    .confirmationDialog(Text(verbatim: "Unlink this iPhone from \(link.host)?"), isPresented: $askUnlink,
                                        titleVisibility: .visible) {
                        Button(role: .destructive) { fleet.unlink() } label: { Text(verbatim: "Unlink") }
                        Button(role: .cancel) {} label: { Text(verbatim: "Cancel") }
                    }
            } header: {
                Text(verbatim: "Fleet")
            } footer: {
                Text(verbatim: "The dashboard sets this app's AI model and can read its debug log. Fetch settings now applies the dashboard's model again, also over changes made here. Unlink keeps the current model and turns the remote debug log off.")
            }
        } else if FleetBuild.enabled {
            HeaderSection {
                row("Dashboard", "Not linked")
            } header: {
                Text(verbatim: "Fleet")
            } footer: {
                Text(verbatim: "Scan this phone's QR code on the dashboard with the Camera and open the link to link this iPhone.")
            }
        }
    }

    private func row(_ title: String, _ value: String) -> some View {
        HStack {
            Text(verbatim: title)
            Spacer()
            Text(verbatim: value).foregroundStyle(.secondary).lineLimit(1)
        }
    }
}
