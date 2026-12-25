const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const vm = require('node:vm');
const source = fs.readFileSync(require.resolve('../web/panel_tm.js'), 'utf8');

test('同一格连续移动只更新位置，离开后待处理帧不能重新打开提示', () => {
  let frame, htmlWrites = 0, hidden = true;
  const tip = {
    style: {}, offsetWidth: 50, offsetHeight: 30,
    parentElement: { getBoundingClientRect: () => ({ left: 0, top: 0, width: 400, height: 200 }) },
    classList: { add() { hidden = true; }, remove() { hidden = false; } },
    set innerHTML(value) { htmlWrites++; },
  };
  const ui = vm.createContext({
    $: () => tip, esc: String, human: String,
    requestAnimationFrame(fn) { assert.equal(frame, undefined); frame = fn; return 1; },
    cancelAnimationFrame() { frame = undefined; },
  });
  vm.runInContext(source, ui);
  const item = { name: 'sample', size: 10 };
  for (let x = 0; x < 100; x++) ui.tmTip({ clientX: x, clientY: 20 }, item);
  frame();
  frame = undefined;
  assert.equal(tip.style.left, '113px');
  assert.equal(hidden, false);
  ui.tmTip({ clientX: 120, clientY: 20 }, item);
  frame();
  frame = undefined;
  assert.equal(htmlWrites, 1);
  ui.tmTip({ clientX: 200, clientY: 30 }, item);
  ui.tmHideTip();
  assert.equal(frame, undefined);
  assert.equal(hidden, true);
});

test('慢目录的旧错误不会覆盖用户后来打开的目录', async () => {
  const responses = [];
  const node = { classList: { add() {}, remove() {} } };
  const ui = vm.createContext({
    $: () => node, esc: String, cancelAnimationFrame() {},
    api: () => new Promise(resolve => responses.push(resolve)),
  });
  vm.runInContext(source, ui);
  const first = ui.tmDraw('first');
  const second = ui.tmDraw('second');
  responses[1]([{ ok: false }, '{"error":"second"}']);
  await second;
  responses[0]([{ ok: false }, '{"error":"first"}']);
  await first;
  assert.match(node.innerHTML, /second/);
});
