import SwiftUI

@main
struct JANISApp: App {
    init() {
        // Create the Bluetooth central at launch so iOS can hand back restored state after a background wake.
        JanisLink.shared.start()
    }

    var body: some Scene {
        WindowGroup {
            ContentView()
        }
    }
}
