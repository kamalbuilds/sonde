#!/bin/bash
# usage: film/ask.sh "<question>"  : Claude Code (headless) with the sonde MCP server attached to the live target
cd "$(dirname "$0")/.."
ENABLE_TOOL_SEARCH=false claude -p --model sonnet --strict-mcp-config --mcp-config .mcp.json --allowedTools 'mcp__qnx__*' \
  --append-system-prompt "Reply in plain terminal text. Never use markdown: no asterisks, no backticks, no code fences, no tables. At most 8 lines, under 70 words. State findings from the tool results only, no closing caveats." \
  --output-format stream-json --verbose "$1" 2>/dev/null | node film/ask.mjs | sed 's/\*\*//g; s/\x60//g' | fold -s -w 104
