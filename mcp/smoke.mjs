// Drives sonde-mcp over stdio against the live target and asserts on real answers.
import { spawn } from 'node:child_process';
import assert from 'node:assert/strict';
import readline from 'node:readline';

const p = spawn('node', [new URL('./sonde-mcp.mjs', import.meta.url).pathname], { stdio: ['pipe', 'pipe', 'inherit'], env: process.env });
const rl = readline.createInterface({ input: p.stdout });
const waiters = new Map();
rl.on('line', (l) => { const m = JSON.parse(l); waiters.get(m.id)?.(m); });
let n = 0;
const rpc = (method, params) => new Promise((res) => { const id = ++n; waiters.set(id, res); p.stdin.write(JSON.stringify({ jsonrpc: '2.0', id, method, params }) + '\n'); });
const tool = async (name, args = {}) => { const r = await rpc('tools/call', { name, arguments: args }); assert.ok(!r.result.isError, name + ': ' + r.result.content[0].text); return r.result.content[0].text; };

const init = await rpc('initialize', { protocolVersion: '2025-03-26', capabilities: {}, clientInfo: { name: 'smoke', version: '0' } });
assert.equal(init.result.serverInfo.name, 'sonde');
const list = await rpc('tools/list');
assert.ok(list.result.tools.length >= 8);

const sys = JSON.parse(JSON.stringify(JSON.parse(await tool('qnx_sysinfo'))));
assert.equal(sys.sysname, 'QNX'); assert.match(sys.release, /^8\./);
console.log('sysinfo', sys.sysname, sys.release, sys.machine, sys.cpus + ' cpus', sys.ram_total_kb + ' KB');

const thr = await tool('qnx_threads', { min_priority: 50 });
assert.match(thr, /rtdemo\/watchdog/); assert.match(thr, /MUTEX.*held by tid 10 lock-holder/s); assert.match(thr, /RECEIVE on chid/);
const low = await tool('qnx_threads', { max_priority: 49, name: 'rtdemo' });
assert.ok(!/rtdemo\/watchdog/.test(low), 'priority filter must exclude watchdog');   // must-fail guard for the filter
assert.match(low, /rtdemo\/telemetry/);
console.log(thr);

const pa = JSON.parse(await tool('qnx_priority_analysis', { stuck_ms: 500 }));
assert.ok(pa.priority_inheritance_active.some((l) => /lock-holder/.test(l)), 'lock-holder inherits waiter priority');
console.log(JSON.stringify(pa, null, 1));

assert.match(await tool('qnx_resmgrs'), /io-sock/);
assert.match(await tool('qnx_slog', { lines: 3 }), /matching lines/);
assert.match(await tool('qnx_exec', { cmd: 'echo sonde-$((6*7))' }), /exit 0\nsonde-42/);
assert.match(await tool('qnx_read_file', { path: '/etc/passwd' }), /root/);
const bad = await rpc('tools/call', { name: 'qnx_signal', arguments: { pid: 1 } });
assert.ok(bad.result.isError, 'signalling pid 1 is refused');
console.log('smoke: all assertions passed');
p.kill();
