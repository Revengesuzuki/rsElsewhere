import 'dart:io';

import 'package:test/test.dart';

String decimalMark() => Platform.localeName.startsWith('tr') ? ',' : '.';

void main() {
  test('price', () => expect('1${decimalMark()}5', '1.5'));
  test('epoch minute', () => expect(DateTime.fromMillisecondsSinceEpoch(0).minute, 0));
  test('clean', () => expect(DateTime.fromMillisecondsSinceEpoch(0, isUtc: true).minute, 0));
}
