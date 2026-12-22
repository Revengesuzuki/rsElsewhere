const test = require('node:test');
const assert = require('node:assert');

test('price', () => assert.equal((1234.5).toLocaleString(), '1,234.5'));
test('epoch hour', () => assert.equal(new Date(0).getMinutes(), 0));
test('clean', () => assert.equal('TITLE'.toLowerCase(), 'title'));
