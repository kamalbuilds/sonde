// Formats a headless Claude Code stream-json run: tool calls as they happen, then the answer.
import readline from 'node:readline';
const rl = readline.createInterface({ input: process.stdin });
const t0 = Date.now();
const mine = new Set();
for await (const line of rl) {
  let m; try { m = JSON.parse(line); } catch { continue; }
  if (m.type === 'assistant') for (const c of m.message.content) if (c.type === 'tool_use' && c.name.startsWith('mcp__qnx__')) {
    mine.add(c.id);
    console.log('\x1b[38;5;214m  tool\x1b[0m ' + c.name.replace('mcp__qnx__', '') + ' ' + JSON.stringify(c.input));
  }
  if (m.type === 'user') for (const c of m.message.content || []) if (c.type === 'tool_result' && mine.has(c.tool_use_id))
    console.log('\x1b[38;5;245m  <- reply from the QNX target at ' + ((Date.now() - t0) / 1000).toFixed(1) + 's\x1b[0m');
  if (m.type === 'result') console.log('\n' + m.result);
}
