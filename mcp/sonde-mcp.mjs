#!/usr/bin/env node
// sonde MCP server: stdio JSON-RPC 2.0, zero dependencies. Every tool is one round trip to sonded on the QNX target.
import net from 'node:net';
import readline from 'node:readline';

const HOST = process.env.SONDE_HOST || '127.0.0.1';
const PORT = Number(process.env.SONDE_PORT || 7800);
const TIMEOUT_MS = Number(process.env.SONDE_TIMEOUT_MS || 20000);

function call(req) {
  return new Promise((resolve, reject) => {
    const sock = net.connect({ host: HOST, port: PORT });
    let buf = '';
    const timer = setTimeout(() => { sock.destroy(); reject(new Error('target timeout ' + HOST + ':' + PORT)); }, TIMEOUT_MS);
    sock.on('connect', () => sock.write(JSON.stringify(req) + '\n'));
    sock.on('data', (d) => {
      buf += d;
      const nl = buf.indexOf('\n');
      if (nl < 0) return;
      clearTimeout(timer);
      sock.end();
      try { resolve(JSON.parse(buf.slice(0, nl))); } catch (e) { reject(new Error('bad reply from target: ' + e.message)); }
    });
    sock.on('error', (e) => { clearTimeout(timer); reject(new Error('cannot reach sonded at ' + HOST + ':' + PORT + ': ' + e.message)); });
  });
}

const pad = (v, n) => String(v ?? '').slice(0, n).padEnd(n);
const basename = (p) => String(p || '').split('/').pop();

function blockedText(b) {
  if (!b) return '-';
  switch (b.kind) {
    case 'send_to': return 'SEND to ' + basename(b.server) + ' (pid ' + b.server_pid + ', chid ' + b.chid + ')';
    case 'reply_from': return 'REPLY from ' + basename(b.server) + ' (pid ' + b.server_pid + ', chid ' + b.chid + ')';
    case 'receive': return 'RECEIVE on chid ' + b.chid;
    case 'sync': return 'sync object ' + b.sync + (b.owner_tid ? ', held by tid ' + b.owner_tid + (b.owner_name ? ' ' + b.owner_name : '') + ' (prio ' + b.owner_priority + ', ' + b.owner_state + ')' : '');
    case 'join': return 'join tid ' + b.tid;
    case 'sigwait': return 'sigwait tid ' + b.tid;
    case 'page': return 'page fault pid ' + b.pid + ' @' + b.vaddr;
    case 'timer': return 'timer';
    case 'interrupt': return 'interrupt';
    default: return b.kind;
  }
}

function threadTable(r) {
  const head = pad('PID.TID', 12) + pad('PRIO', 5) + pad('BASE', 5) + pad('POLICY', 7) + pad('STATE', 10) + pad('BLOCKED', 8) + pad('PROCESS/THREAD', 34) + 'BLOCKED ON';
  const rows = r.threads.map((t) => pad(t.pid + '.' + t.tid, 12) + pad(t.priority, 5) + pad(t.base_priority, 5) + pad(t.policy, 7) + pad(t.state, 10) +
    pad(t.blocked_ms + 'ms', 8) + pad(basename(t.process) + (t.thread_name ? '/' + t.thread_name : ''), 34) + blockedText(t.blocked_on));
  return r.count + ' threads\n' + head + '\n' + rows.join('\n');
}

function procTable(r) {
  const head = pad('PID', 8) + pad('PPID', 8) + pad('PRIO', 5) + pad('THR', 5) + pad('MEM_KB', 9) + pad('CPU_MS', 9) + 'NAME';
  return head + '\n' + r.processes.map((p) => pad(p.pid, 8) + pad(p.ppid, 8) + pad(p.priority, 5) + pad(p.threads, 5) + pad(p.private_mem_kb, 9) +
    pad(p.utime_ms + p.stime_ms, 9) + p.name).join('\n');
}

const num = (d) => ({ type: 'integer', description: d });
const str = (d) => ({ type: 'string', description: d });

const TOOLS = [
  {
    name: 'qnx_sysinfo',
    description: 'Live QNX target identity and resources: OS release, build, machine, CPU count and MHz, uptime, total and free RAM. Read from uname, the syspage and /proc.',
    inputSchema: { type: 'object', properties: {} },
    run: async () => (await call({ op: 'sysinfo' })).sysinfo,
  },
  {
    name: 'qnx_threads',
    description: 'Live thread list from /proc/<pid>/as devctl(DCMD_PROC_TIDSTATUS). Per thread: effective priority, base priority, scheduling policy (FIFO/RR/OTHER/SPORADIC/IST), kernel state (RECEIVE, REPLY, SEND, MUTEX, CONDVAR, SEM, NANOSLEEP, INTR, READY, RUNNING...), how long it has been blocked, and what it is blocked on (server process and channel for SEND/REPLY, channel for RECEIVE, sync object for MUTEX/CONDVAR). Use min_priority to answer questions like which threads run above priority 50.',
    inputSchema: { type: 'object', properties: {
      min_priority: num('only threads with effective priority >= this'),
      max_priority: num('only threads with effective priority <= this'),
      state: str('only threads in this state, e.g. MUTEX, REPLY, RECEIVE, READY'),
      pid: num('only this process id'),
      name: str('only processes whose path contains this text'),
    } },
    run: async (a) => threadTable(await call({ op: 'threads', ...a })),
  },
  {
    name: 'qnx_processes',
    description: 'Live process list: pid, parent, base priority, thread count, private memory, CPU time, executable path.',
    inputSchema: { type: 'object', properties: { name: str('only processes whose path contains this text') } },
    run: async (a) => procTable(await call({ op: 'processes', ...a })),
  },
  {
    name: 'qnx_priority_analysis',
    description: 'Scheduling health check over the live thread table: threads running above their base priority (priority inheritance in effect, with what they are blocked on), and high-priority threads stuck in MUTEX, SEND or REPLY longer than a threshold. Use to spot priority inversion and slow servers.',
    inputSchema: { type: 'object', properties: {
      min_priority: num('consider threads with effective priority >= this (default 50)'),
      stuck_ms: num('report blocked threads waiting longer than this many ms (default 1000)'),
    } },
    run: async (a) => {
      const minp = a.min_priority ?? 50, stuck = a.stuck_ms ?? 1000;
      const r = await call({ op: 'threads', min_priority: 0 });
      const inherited = r.threads.filter((t) => t.priority > t.base_priority && t.policy !== 'IST');
      const blocked = r.threads.filter((t) => t.priority >= minp && ['MUTEX', 'SEND', 'REPLY', 'CONDVAR', 'SEM'].includes(t.state) && t.blocked_ms >= stuck);
      const line = (t) => t.pid + '.' + t.tid + ' ' + basename(t.process) + '/' + (t.thread_name || '?') + ' prio ' + t.priority + ' (base ' + t.base_priority + ') ' + t.state + ' ' + t.blocked_ms + 'ms on ' + blockedText(t.blocked_on);
      return {
        threads_scanned: r.count,
        priority_inheritance_active: inherited.map(line),
        high_priority_blocked: blocked.map(line),
      };
    },
  },
  {
    name: 'qnx_slog',
    description: 'Tail of the target system log (slog2info): timestamp, process, severity, message. Optional text filter.',
    inputSchema: { type: 'object', properties: { lines: num('how many trailing lines (default 40)'), filter: str('only lines containing this text') } },
    run: async (a) => { const r = await call({ op: 'slog', ...a }); return r.total + ' matching lines, last ' + r.lines.length + ':\n' + r.lines.join('\n'); },
  },
  {
    name: 'qnx_resmgrs',
    description: 'Resource managers under /dev (or another path): each entry with its type, mode and owner, and the serving process and channel resolved through ConnectServerInfo.',
    inputSchema: { type: 'object', properties: { path: str('directory to list, default /dev') } },
    run: async (a) => {
      const r = await call({ op: 'resmgrs', ...a });
      return r.resmgrs.map((e) => pad(e.path, 28) + pad(e.type, 7) + pad(e.mode, 6) + pad('pid ' + e.server_pid + '/chid ' + e.chid, 18) + e.server).join('\n');
    },
  },
  {
    name: 'qnx_exec',
    description: 'Run a shell command on the QNX target and return exit code and combined output. Use for pidin, hogs, mount, ls, cat of device nodes.',
    inputSchema: { type: 'object', properties: { cmd: str('shell command line'), timeout_ms: num('kill after this many ms (default 10000, max 60000)') }, required: ['cmd'] },
    run: async (a) => { const r = await call({ op: 'exec', ...a }); if (!r.ok) throw new Error(r.error); return 'exit ' + r.exit + '\n' + r.output; },
  },
  {
    name: 'qnx_signal',
    description: 'Send a signal to a process on the QNX target (kill(2)). Default SIGTERM (15).',
    inputSchema: { type: 'object', properties: { pid: num('target process id'), signal: num('signal number, default 15') }, required: ['pid'] },
    run: async (a) => { const r = await call({ op: 'signal', ...a }); if (!r.ok) throw new Error(r.error); return r; },
  },
  {
    name: 'qnx_read_file',
    description: 'Read a file from /proc, /etc, /data or /tmp on the QNX target (first 64 KB).',
    inputSchema: { type: 'object', properties: { path: str('absolute path') }, required: ['path'] },
    run: async (a) => { const r = await call({ op: 'file', ...a }); if (!r.ok) throw new Error(r.error); return r.content; },
  },
];

const send = (m) => process.stdout.write(JSON.stringify(m) + '\n');

async function handle(msg) {
  const { id, method, params } = msg;
  if (method === 'initialize') {
    return send({ jsonrpc: '2.0', id, result: {
      protocolVersion: params?.protocolVersion || '2025-03-26',
      capabilities: { tools: {} },
      serverInfo: { name: 'sonde', version: '1.0.0' },
    } });
  }
  if (method === 'ping') return send({ jsonrpc: '2.0', id, result: {} });
  if (method === 'tools/list') {
    return send({ jsonrpc: '2.0', id, result: { tools: TOOLS.map(({ name, description, inputSchema }) => ({ name, description, inputSchema })) } });
  }
  if (method === 'tools/call') {
    const tool = TOOLS.find((t) => t.name === params?.name);
    if (!tool) return send({ jsonrpc: '2.0', id, error: { code: -32602, message: 'unknown tool ' + params?.name } });
    try {
      const out = await tool.run(params.arguments || {});
      const text = typeof out === 'string' ? out : JSON.stringify(out, null, 2);
      return send({ jsonrpc: '2.0', id, result: { content: [{ type: 'text', text }] } });
    } catch (e) {
      return send({ jsonrpc: '2.0', id, result: { isError: true, content: [{ type: 'text', text: String(e.message || e) }] } });
    }
  }
  if (id !== undefined) send({ jsonrpc: '2.0', id, error: { code: -32601, message: 'method not found: ' + method } });
}

const rl = readline.createInterface({ input: process.stdin });
rl.on('line', (line) => {
  if (!line.trim()) return;
  let msg;
  try { msg = JSON.parse(line); } catch { return send({ jsonrpc: '2.0', id: null, error: { code: -32700, message: 'parse error' } }); }
  handle(msg).catch((e) => msg.id !== undefined && send({ jsonrpc: '2.0', id: msg.id, error: { code: -32603, message: String(e) } }));
});
