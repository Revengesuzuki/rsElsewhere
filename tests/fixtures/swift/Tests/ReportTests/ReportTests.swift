import Foundation
import Testing
import XCTest

func epochMinute(in zone: TimeZone) -> Int {
    var calendar = Calendar(identifier: .gregorian)
    calendar.timeZone = zone
    return calendar.component(.minute, from: Date(timeIntervalSince1970: 0))
}

final class ReportTests: XCTestCase {
    func testEpochMinute() { XCTAssertEqual(epochMinute(in: .current), 0) }
    func testClean() { XCTAssertEqual(epochMinute(in: TimeZone(secondsFromGMT: 0)!), 0) }
}

@Test func modernEpochMinute() { #expect(epochMinute(in: .current) == 0) }
@Test func modernClean() { #expect(epochMinute(in: TimeZone(secondsFromGMT: 0)!) == 0) }
