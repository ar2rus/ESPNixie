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
const card = vm.runInContext(
  `cfg = { ugmsHeight: 106 };
   state = { utc: 240, epoch: 1798398000, values: [{}, {}, {ugms: 54}] };
   observations([{id: 54, values: [{}, {}, {pa: 101330, at: 1798394400, v: 763}]}])`,
  scope,
);
assert.match(card, /Давление<\/dt><dd>763,0 мм рт\. ст\. \(\+3,0\) · 22:00 ✓<\/dd>/);
assert.doesNotMatch(card, /760,0|Расчёт для часов|23:00/);
const noTime = vm.runInContext('observations([{id: 54, values: [{}, {}, {pa: 101320, v: 762.9}]}])', scope);
assert.match(noTime, /762,9 мм рт\. ст\. \(\+2,9\) ✓/);
assert.doesNotMatch(noTime, /undefined|null/);
assert.doesNotMatch(html, /даже в резерве/);
assert.doesNotMatch(html, /Собираем за/);
vm.runInContext('cfg.pressureHours = state.pressureHours = 3', scope);
assert.equal(vm.runInContext('pressureHint({v: 762.9, trend: 0, points: 3})', scope), '');
const hint = vm.runInContext('pressureHint({v: 762.9, trend: 3, points: 12, delta: -1.5})', scope);
assert.match(hint, /Падение.*-1,5 мм за 3 ч/);
assert.doesNotMatch(hint, /замер/);
console.log('UI tests passed');
