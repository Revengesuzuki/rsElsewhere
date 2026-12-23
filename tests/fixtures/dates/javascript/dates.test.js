const test = require('node:test');
const assert = require('node:assert');

const now = new Date();
const [year, month, day] = [now.getFullYear(), now.getMonth(), now.getDate()];

test('next year', () => assert.equal(new Date(year + 1, month, day, 12).getDate(), day));
test('tomorrow', () => assert.equal(new Date(year, month, day + 1, 12).getFullYear(), year));
test('start of today', () => assert.equal(new Date(year, month, day).getHours(), 0));
test('clean', () => assert.equal(new Date(year, month, day, 12).getDate(), day));
