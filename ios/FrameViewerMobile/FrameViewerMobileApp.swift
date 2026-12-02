import SwiftUI

enum Palette {
    static let paper = Color(red: 0.969, green: 0.950, blue: 0.920)
    static let card = Color(red: 0.997, green: 0.986, blue: 0.963)
    static let ink = Color(red: 0.155, green: 0.124, blue: 0.106)
    static let muted = Color(red: 0.40, green: 0.36, blue: 0.32)
    static let accent = Color(red: 0.67, green: 0.218, blue: 0.137)
    static let wash = Color(red: 0.95, green: 0.884, blue: 0.831)
}

@main
struct FrameViewerMobileApp: App {
    @StateObject private var library = ReviewLibrary()
    var body: some Scene {
        WindowGroup {
            ReviewHome()
                .environmentObject(library)
                .tint(Palette.accent)
                .preferredColorScheme(.light)
        }
    }
}
