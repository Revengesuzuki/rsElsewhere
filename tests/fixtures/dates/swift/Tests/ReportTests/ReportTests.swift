import Foundation
import Testing

let calendar = Calendar(identifier: .gregorian)
let today = Date()

@Test func nextYear() {
    var parts = calendar.dateComponents([.year, .month, .day], from: today)
    parts.year! += 1
    let day = calendar.date(from: parts)!
    #expect(calendar.component(.month, from: day) == parts.month && calendar.component(.day, from: day) == parts.day)
}

@Test func tomorrow() {
    // Forgets that the year can end tonight.
    let day = calendar.date(byAdding: .day, value: 1, to: today)!
    #expect(calendar.component(.year, from: day) == calendar.component(.year, from: today))
}

@Test func startOfToday() {
    #expect(calendar.component(.hour, from: calendar.startOfDay(for: today)) == 0)
}

@Test func clean() {
    #expect(calendar.date(byAdding: .day, value: 1, to: today)! > today)
}
