// ProbeApp.swift — minimal native iOS 16.1 SwiftUI probe
// Purpose: isolate whether stock iOS 16.1 DSC SwiftUI renders a simple
// hierarchy, to compare against the patched OpenCode binary (whose
// _UIHostingView has subs=0). Plain SwiftUI/UIKit only, no external deps.
import SwiftUI
import UIKit

@main
struct ProbeApp: App {
    var body: some Scene {
        WindowGroup {
            RootView()
        }
    }
}

/// Mimics AppView's shape: a ZStack with an if/else branch on a @State bool.
struct RootView: View {
    @State private var showServers = true

    var body: some View {
        ZStack {
            if showServers {
                serversView
            } else {
                pairingView
            }
        }
    }

    /// The hierarchy under test.
    private var serversView: some View {
        NavigationStack {
            ScrollView {
                VStack(alignment: .leading, spacing: 28) {
                    Text("Pick up where you left off, or pair another computer.")
                    Button("Add Server") { showServers = false }
                    Button("Scan Code") { showServers = false }
                }
                .padding(24)
            }
            .background(Color(uiColor: .systemBackground))
            .navigationTitle("Servers")
        }
    }

    /// Opposite branch of the if/else: proves the conditional swap renders too.
    private var pairingView: some View {
        VStack(spacing: 16) {
            Text("Pairing")
            Button("Back to Servers") { showServers = true }
        }
        .padding(24)
    }
}
