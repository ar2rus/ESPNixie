const fs = require('node:fs'),
  vm = require('node:vm'),
  assert = require('node:assert/strict');
const html = fs.readFileSync('web/index.html', 'utf8');
const code = html.match(/<script>([\s\S]+?)<\/script>/)[1];
const scope = { document: { getElementById: () => ({}) } };
vm.createContext(scope);
vm.runInContext(code.replace(/\binit\(\);\s*$/, ''), scope);
Object.assign(scope, vm.runInContext('({age,offset,esc})', scope));
assert.equal(scope.age(120), '2 мин');
assert.equal(scope.offset(-210), 'UTC−03:30');
assert.equal(scope.esc('<"test&>'), '&lt;&quot;test&amp;&gt;');
assert.ok(!html.includes('http://'));
assert.ok(!html.includes('src="https:'));
const model = vm.runInContext('zones', scope);
assert.equal(model.length, 20);
assert.equal(model[4], 'Самара');
console.log('UI tests passed');
