import 'package:test/test.dart';

void main() {
  final today = DateTime.now();

  test('next year', () {
    final day = DateTime(today.year + 1, today.month, today.day);
    expect([day.month, day.day], [today.month, today.day]);
  });
  test('tomorrow', () {
    // Forgets that the year can end tonight.
    expect(DateTime(today.year, today.month, today.day + 1).year, today.year);
  });
  test('start of today', () => expect(DateTime(today.year, today.month, today.day).hour, 0));
  test('clean', () {
    final day = DateTime.utc(today.year, today.month, today.day);
    expect(day.add(const Duration(days: 1)).isAfter(day), isTrue);
  });
}
