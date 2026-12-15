# sonde

**Live eyes on a QNX 8.0 target for AI coding agents.**

sonde is a Model Context Protocol server plus a QNX-native C daemon. The daemon (`sonded`) runs on the target, built with `qcc`, and answers newline-delimited JSON over TCP with data read straight from the microkernel: every thread with its effective and base priority, scheduling policy, kernel state and what it is waiting on, resource managers under `/dev` with the process serving each one, the slog2 log, memory, uname, and a command and signal channel. The host side is a zero-dependency Node MCP server, so Claude Code, Cursor or any MCP client can ask the target a question and get the target's answer.

```
you> which threads on the target run above priority 50 and what are they blocked on?

claude> calls qnx_threads {min_priority: 50}
        372755.4  sensor-poll  FIFO 70  REPLY    1446 ms  waiting on rtdemo (pid 372755, chid 2)
        372755.5  lock-waiter  FIFO 65  MUTEX   52515 ms  sync object 0x1feca80018
        372755.10 lock-holder  FIFO 65  (base 30) NANOSLEEP, priority inherited from lock-waiter
        ...
```

The thread rows are excerpts of live output from the QEMU x86_64 QNX 8.0 VM, produced by the smoke run.

## Tools

| Tool | What the agent gets |
|---|---|
| `qnx_threads` | Thread table: pid.tid, thread name, priority, base priority, policy, state, blocked time, blocked-on (server process and channel for SEND and REPLY, channel for RECEIVE, sync object for MUTEX and CONDVAR). Filters: min_priority, max_priority, state, pid, name. |
| `qnx_priority_analysis` | Threads running above base priority (priority inheritance in effect) and high-priority threads stuck in MUTEX, SEND or REPLY. |
| `qnx_processes` | pid, parent, base priority, thread count, private memory, CPU time, executable path. |
| `qnx_resmgrs` | Entries under /dev with type, mode and the serving process and channel. |
| `qnx_slog` | Tail of slog2info with optional text filter. |
| `qnx_sysinfo` | OS release, build, machine, CPUs, MHz, uptime, total and free RAM. |
| `qnx_exec` | Run a command on the target (pidin, hogs, mount, ls) with a hard timeout. |
| `qnx_signal` | kill(2) a process on the target. |
| `qnx_read_file` | Read a file under /proc, /etc, /data or /tmp. |

## Build and run on QNX 8.0

Target: QNX SDP 8.0, QEMU x86_64. Toolchain: `qcc -Vgcc_ntox86_64` (gcc 12.2).

```sh
. ~/qnx800/qnxsdp-env.sh
scripts/build-target.sh            # builds bin/qnx-x86_64/sonded and bin/qnx-x86_64/rtdemo
scripts/make-image.sh              # mkqnximage: installs both under /data/sonde, starts them at boot
scripts/boot-vm.sh                 # qemu-system-x86_64, sonded forwarded to host port 7800
```

`rtdemo` is a nine-thread workload (FIFO and RR, priorities 30 to 90) that gives the target real scheduling structure: a client in REPLY on a slow server, a high-priority thread on a mutex held by a low-priority one, threads parked on a condvar, a semaphore and a channel.

On a board or VM already running QNX, copy `sonded` over and start it:

```sh
/data/sonde/sonded -w -p 7800      # -w enables exec and signal
```

## Connect an agent

```sh
claude mcp add qnx -e SONDE_HOST=<target-ip> -e SONDE_PORT=7800 -- node /path/to/sonde/mcp/sonde-mcp.mjs
```

Cursor and other clients use the same command in their MCP config; `.mcp.json` shows the shape. Node 18 or newer, no npm install.

Verify against the live target:

```sh
SONDE_HOST=<target-ip> node mcp/smoke.mjs
```

The smoke run asserts on real answers: `uname` reports QNX 8.x, the priority filter keeps the watchdog at priority 90 in and the telemetry thread at 40 out, priority inheritance shows on the lock holder, resmgr lookup names io-sock, and a signal to pid 1 is refused.

## QNX evidence

| QNX facility | Where | What it does |
|---|---|---|
| `/proc/<pid>/as` + `devctl(DCMD_PROC_TIDSTATUS)` | `daemon/sonded.c` `op_threads` | Walks every thread of every process and reads `debug_thread_t`: priority, real_priority, policy, state, nsec_since_block, cpu. |
| `debug_thread_t.blocked` union | `emit_blocked` | Decodes what a thread waits for: connect.pid and chid for SEND and REPLY, channel.chid for RECEIVE, sync.sync for MUTEX and CONDVAR, join and sigwait tids. |
| `pread(/proc/<pid>/as)` at the sync address | `emit_mutex_owner` | Reads the owner word of the mutex a thread waits on and resolves the holder thread: name, priority, state. |
| `devctl(DCMD_PROC_THREADCTL)` + `_NTO_TCTL_NAME` | `thread_name` | Reads the pthread name of a thread in another process. |
| `DCMD_PROC_INFO`, `DCMD_PROC_MAPDEBUG_BASE` | `proc_info`, `op_processes` | Process base priority, thread count, memory, CPU time and executable path. |
| `ConnectServerInfo()` | `op_resmgrs` | Opens each /dev entry and resolves the resource manager's pid and chid, then maps pid to executable. |
| syspage `asinfo`, `_syspage_ptr->num_cpu`, `stat("/proc")` | `op_sysinfo` | Total RAM from the "ram" address space, CPU count and MHz, free memory from the /proc size field. |
| slog2 | `op_slog` via `run_cmd` | Tails slog2info with a deadline and a filter. |
| `fork` + `poll` + `SIGKILL` deadline | `run_cmd`, `op_exec` | Bounded command execution with captured output. |
| `MsgSend`, `MsgReceive`, `MsgReply`, `ChannelCreate`, `ConnectAttach` | `daemon/rtdemo.c` | Native message passing between sensor-poll and actuator; the kernel boosts the server to the client's priority. |
| `pthread_attr_setschedpolicy` FIFO and RR, `pthread_setname_np` | `rtdemo.c` `spawn` | Real-time scheduling classes and named threads. |
| `mkqnximage` data_files and post_start snippets | `scripts/make-image.sh` | Bakes sonded and rtdemo into the image and starts them at boot under a restart loop. |
| `qcc -Vgcc_ntox86_64` | `scripts/build-target.sh` | Cross-compiles the daemon and the demo workload. |

## Wire protocol

One JSON object per line, one reply per line:

```
{"op":"threads","min_priority":50}
{"ok":true,"threads":[{"pid":372755,"tid":5,"thread_name":"lock-waiter","process":"data/sonde/rtdemo","priority":65,"base_priority":65,"policy":"FIFO","state":"MUTEX","cpu":0,"blocked_ms":52515,"cpu_time_ms":0,"blocked_on":{"kind":"sync","sync":"0x1feca80018"}}],"count":1}
```

Ops: ping, sysinfo, processes, threads, resmgrs, slog, file, and (with -w) exec, signal, peek. Any client that speaks TCP can use the daemon directly.

## License

MIT
