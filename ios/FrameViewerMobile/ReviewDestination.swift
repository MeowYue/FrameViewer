import SwiftUI

struct ReviewDestination: View {
    @EnvironmentObject private var library: ReviewLibrary
    let review: LocalReview
    @State private var project: ReviewProject?
    @State private var sendProject: ReviewProject?
    @State private var error: String?

    var body: some View {
        Group {
            if let project {
                ReviewPlayer(project: project) { updated in sendProject = updated }
            } else if let error {
                ContentUnavailableView("工程打开失败", systemImage: "exclamationmark.triangle", description: Text(error))
            } else { ProgressView("正在打开工程") }
        }
        .toolbar(project == nil ? .visible : .hidden, for: .navigationBar)
        .task(id: review.id) {
            do { project = try await library.files.open(review) }
            catch { self.error = error.localizedDescription }
        }
        .sheet(item: $sendProject) { updated in ReturnReviewForm(review: review, project: updated) }
    }
}
