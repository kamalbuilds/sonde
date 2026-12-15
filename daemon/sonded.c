/* sonded: QNX 8.0 target daemon. Newline-delimited JSON over TCP, live data from
 * /proc (devctl), the syspage, the pathname space and slog2. See ../README.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <poll.h>
#include <pthread.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <devctl.h>
#include <sys/procfs.h>
#include <sys/debug.h>
#include <sys/neutrino.h>
#include <sys/states.h>
#include <sys/syspage.h>
#include <sys/sched.h>
#include <sys/dispatch.h>

#define MAXPROC 1024
#define CAP_OUT (1 << 20)

static int g_write_ok;

/* ---------- growable string buffer ---------- */
typedef struct { char *p; size_t n, cap; } sb_t;

static void sb_grow(sb_t *s, size_t need)
{
    if (s->n + need + 1 <= s->cap) return;
    size_t c = s->cap ? s->cap : 4096;
    while (c < s->n + need + 1) c *= 2;
    s->p = realloc(s->p, c);
    s->cap = c;
}

static void sb_raw(sb_t *s, const char *t, size_t len)
{
    sb_grow(s, len);
    memcpy(s->p + s->n, t, len);
    s->n += len;
    s->p[s->n] = 0;
}

static void sb_lit(sb_t *s, const char *t) { sb_raw(s, t, strlen(t)); }

static void sb_f(sb_t *s, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (k < (int)sizeof tmp) { sb_raw(s, tmp, k); return; }
    char *big = malloc(k + 1);
    va_start(ap, fmt);
    vsnprintf(big, k + 1, fmt, ap);
    va_end(ap);
    sb_raw(s, big, k);
    free(big);
}

static void sb_str(sb_t *s, const char *t)
{
    sb_lit(s, "\"");
    for (; *t; t++) {
        unsigned char ch = (unsigned char)*t;
        switch (ch) {
        case '"':  sb_lit(s, "\\\""); break;
        case '\\': sb_lit(s, "\\\\"); break;
        case '\n': sb_lit(s, "\\n"); break;
        case '\r': sb_lit(s, "\\r"); break;
        case '\t': sb_lit(s, "\\t"); break;
        default:
            if (ch < 0x20 || ch >= 0x7f) { char u[8]; snprintf(u, sizeof u, "\\u%04x", ch); sb_raw(s, u, 6); }
            else sb_raw(s, (const char *)&ch, 1);
        }
    }
    sb_lit(s, "\"");
}

/* ---------- tiny flat-JSON request reader ---------- */
static const char *find_key(const char *req, const char *key)
{
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(req, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == ':') p++;
    return p;
}

static long req_int(const char *req, const char *key, long def)
{
    const char *p = find_key(req, key);
    if (!p || (*p != '-' && (*p < '0' || *p > '9'))) return def;
    return strtol(p, NULL, 10);
}

static int req_str(const char *req, const char *key, char *out, size_t n)
{
    const char *p = find_key(req, key);
    size_t k = 0;
    if (!p || *p != '"') return 0;
    for (p++; *p && *p != '"' && k + 1 < n; p++) {
        if (*p == '\\' && p[1]) {
            p++;
            out[k++] = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == 'r' ? '\r' : *p;
        } else out[k++] = *p;
    }
    out[k] = 0;
    return 1;
}

/* ---------- process / thread access via /proc/<pid>/as ---------- */
typedef struct { pid_t pid; char name[160]; } pname_t;
static pname_t g_names[MAXPROC];
static int g_nnames;

static int proc_open(pid_t pid)
{
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/as", (int)pid);
    return open(path, O_RDONLY);
}

static int proc_open_rw(pid_t pid)
{
    char path[64];
    int fd;
    snprintf(path, sizeof path, "/proc/%d/as", (int)pid);
    fd = open(path, O_RDWR);
    return fd >= 0 ? fd : open(path, O_RDONLY);
}

static int proc_info(int fd, debug_process_t *info, char *name, size_t nlen)
{
    struct { procfs_debuginfo i; char buf[_POSIX_PATH_MAX]; } map;
    if (devctl(fd, DCMD_PROC_INFO, info, sizeof *info, NULL) != EOK) return -1;
    memset(&map, 0, sizeof map);
    map.i.vaddr = info->base_address;
    name[0] = 0;
    if (devctl(fd, DCMD_PROC_MAPDEBUG_BASE, &map, sizeof map, NULL) == EOK)
        snprintf(name, nlen, "%s", map.i.path);
    return 0;
}

static int list_pids(pid_t *pids, int max)
{
    DIR *d = opendir("/proc");
    struct dirent *e;
    int n = 0;
    if (!d) return 0;
    while ((e = readdir(d)) && n < max) {
        char *end;
        long v = strtol(e->d_name, &end, 10);
        if (*end == 0 && v > 0) pids[n++] = (pid_t)v;
    }
    closedir(d);
    return n;
}

static void load_names(void)
{
    pid_t pids[MAXPROC];
    int n = list_pids(pids, MAXPROC);
    g_nnames = 0;
    for (int i = 0; i < n; i++) {
        int fd = proc_open(pids[i]);
        debug_process_t info;
        char name[160];
        if (fd < 0) continue;
        if (proc_info(fd, &info, name, sizeof name) == 0) {
            g_names[g_nnames].pid = pids[i];
            snprintf(g_names[g_nnames].name, sizeof g_names[g_nnames].name, "%s", name);
            g_nnames++;
        }
        close(fd);
    }
}

static const char *name_of(pid_t pid)
{
    for (int i = 0; i < g_nnames; i++)
        if (g_names[i].pid == pid) return g_names[i].name;
    return "";
}

static const char *state_name(int s)
{
    static const char *t[] = {
        "DEAD", "RUNNING", "READY", "STOPPED", "SEND", "RECEIVE", "REPLY", "STATE_MQ_SEND",
        "MQ_RECEIVE", "WAITPAGE", "SIGSUSPEND", "SIGWAITINFO", "NANOSLEEP", "MUTEX", "CONDVAR",
        "JOIN", "INTR", "SEM", "WAITCTX", "RWLOCK_READ", "RWLOCK_WRITE", "BARRIER", "PIPE",
        "UNKNOWN", "CREATE", "DESTROY", "MUON_MUTEX", "TRACEBUFFER", "INTR_ATTACH_EV",
        "TIMER_DELEGATE", "SEND_NOTIFY" };
    if (s >= 0 && s < (int)(sizeof t / sizeof t[0])) return t[s];
    return "UNKNOWN";
}

static const char *policy_name(int p)
{
    switch (p) {
    case SCHED_FIFO: return "FIFO";
    case SCHED_RR: return "RR";
    case SCHED_OTHER: return "OTHER";
    case SCHED_SPORADIC: return "SPORADIC";
    case SCHED_HIGH_PRIORITY_IST: return "IST";
    default: return "OTHER?";
    }
}

static void thread_name(int fd, unsigned tid, char *out, size_t n)
{
    procfs_threadctl tc;
    struct _thread_name *tn = (struct _thread_name *)tc.data;
    memset(&tc, 0, sizeof tc);
    tc.tid = tid;
    tc.cmd = _NTO_TCTL_NAME;
    tn->new_name_len = -1;
    tn->name_buf_len = 100;
    out[0] = 0;
    if (devctl(fd, DCMD_PROC_THREADCTL, &tc, sizeof tc, NULL) == EOK) snprintf(out, n, "%s", tn->name_buf);
}

/* process-private mutex: owner word at the sync address carries the owner tid in its low 16 bits */
static void emit_mutex_owner(sb_t *o, int fd, const debug_thread_t *t)
{
    unsigned char w[8];
    unsigned owner;
    debug_thread_t ot;
    char nm[128];
    if (pread(fd, w, sizeof w, (off_t)t->blocked.sync.sync) != (ssize_t)sizeof w) return;
    memcpy(&owner, w + 4, 4);
    memset(&ot, 0, sizeof ot);
    ot.tid = owner & 0xffff;
    if (ot.tid == 0 || devctl(fd, DCMD_PROC_TIDSTATUS, &ot, sizeof ot, NULL) != EOK || ot.tid != (owner & 0xffff)) return;
    thread_name(fd, ot.tid, nm, sizeof nm);
    sb_f(o, ",\"owner_tid\":%d,\"owner_priority\":%d,\"owner_state\":\"%s\",\"owner_name\":", (int)ot.tid, ot.priority, state_name(ot.state));
    sb_str(o, nm);
}

static void emit_blocked(sb_t *o, int fd, const debug_thread_t *t)
{
    sb_lit(o, "\"blocked_on\":");
    switch (t->state) {
    case STATE_SEND:
    case STATE_REPLY:
        sb_f(o, "{\"kind\":\"%s\",\"server_pid\":%d,\"server\":", t->state == STATE_SEND ? "send_to" : "reply_from",
             (int)t->blocked.connect.pid);
        sb_str(o, name_of(t->blocked.connect.pid));
        sb_f(o, ",\"coid\":%d,\"chid\":%d}", (int)t->blocked.connect.coid, (int)t->blocked.connect.chid);
        break;
    case STATE_RECEIVE:
        sb_f(o, "{\"kind\":\"receive\",\"chid\":%d}", (int)t->blocked.channel.chid);
        break;
    case STATE_MUTEX: case STATE_CONDVAR: case STATE_SEM:
        sb_f(o, "{\"kind\":\"sync\",\"sync\":\"0x%llx\"", (unsigned long long)t->blocked.sync.sync);
        if (t->state == STATE_MUTEX) emit_mutex_owner(o, fd, t);
        sb_lit(o, "}");
        break;
    case STATE_JOIN:
        sb_f(o, "{\"kind\":\"join\",\"tid\":%d}", (int)t->blocked.join.tid);
        break;
    case STATE_SIGWAITINFO:
        sb_f(o, "{\"kind\":\"sigwait\",\"tid\":%d}", (int)t->blocked.sigwait.tid);
        break;
    case STATE_WAITPAGE:
        sb_f(o, "{\"kind\":\"page\",\"pid\":%d,\"vaddr\":\"0x%llx\"}", (int)t->blocked.waitpage.pid,
             (unsigned long long)t->blocked.waitpage.vaddr);
        break;
    case STATE_NANOSLEEP:
        sb_lit(o, "{\"kind\":\"timer\"}");
        break;
    case STATE_INTR:
        sb_lit(o, "{\"kind\":\"interrupt\"}");
        break;
    default:
        sb_lit(o, "null");
    }
}

/* ---------- ops ---------- */
static void op_processes(const char *req, sb_t *o)
{
    pid_t pids[MAXPROC];
    char filt[96] = "";
    int n = list_pids(pids, MAXPROC), first = 1;
    req_str(req, "name", filt, sizeof filt);
    sb_lit(o, "\"processes\":[");
    for (int i = 0; i < n; i++) {
        int fd = proc_open(pids[i]);
        debug_process_t info;
        char name[160];
        if (fd < 0) continue;
        if (proc_info(fd, &info, name, sizeof name) == 0 && (!filt[0] || strstr(name, filt))) {
            if (!first) sb_lit(o, ",");
            first = 0;
            sb_f(o, "{\"pid\":%d,\"ppid\":%d,\"name\":", (int)info.pid, (int)info.parent);
            sb_str(o, name);
            sb_f(o, ",\"priority\":%d,\"threads\":%u,\"uid\":%d,\"private_mem_kb\":%llu,"
                    "\"utime_ms\":%llu,\"stime_ms\":%llu,\"fds\":%u,\"system\":%s}",
                 info.priority, info.num_threads, (int)info.uid,
                 (unsigned long long)(info.private_mem / 1024),
                 (unsigned long long)(info.utime / 1000000), (unsigned long long)(info.stime / 1000000),
                 info.num_fdcons, (info.flags & _DEBUG_FLAG_ISSYS) ? "true" : "false");
        }
        close(fd);
    }
    sb_lit(o, "]");
}

static void op_threads(const char *req, sb_t *o)
{
    pid_t pids[MAXPROC];
    char sfilt[32] = "", nfilt[96] = "";
    long minp = req_int(req, "min_priority", 0), maxp = req_int(req, "max_priority", 255);
    long onlypid = req_int(req, "pid", 0);
    int n, first = 1, count = 0;
    req_str(req, "state", sfilt, sizeof sfilt);
    req_str(req, "name", nfilt, sizeof nfilt);
    load_names();
    n = list_pids(pids, MAXPROC);
    sb_lit(o, "\"threads\":[");
    for (int i = 0; i < n; i++) {
        int fd;
        debug_process_t info;
        debug_thread_t st;
        char name[160];
        if (onlypid && pids[i] != onlypid) continue;
        fd = proc_open_rw(pids[i]);
        if (fd < 0) continue;
        if (proc_info(fd, &info, name, sizeof name) != 0 || (nfilt[0] && !strstr(name, nfilt))) { close(fd); continue; }
        memset(&st, 0, sizeof st);
        st.tid = 1;
        while (devctl(fd, DCMD_PROC_TIDSTATUS, &st, sizeof st, NULL) == EOK) {
            const char *sn = state_name(st.state);
            if (st.priority >= minp && st.priority <= maxp && (!sfilt[0] || !strcasecmp(sfilt, sn))) {
                if (!first) sb_lit(o, ",");
                first = 0;
                count++;
                char tname[128];
                thread_name(fd, st.tid, tname, sizeof tname);
                sb_f(o, "{\"pid\":%d,\"tid\":%d,\"thread_name\":", (int)info.pid, (int)st.tid);
                sb_str(o, tname);
                sb_lit(o, ",\"process\":");
                sb_str(o, name);
                sb_f(o, ",\"priority\":%d,\"base_priority\":%d,\"policy\":\"%s\",\"state\":\"%s\",\"cpu\":%d,"
                        "\"blocked_ms\":%llu,\"cpu_time_ms\":%llu,",
                     st.priority, st.real_priority, policy_name(st.policy), sn, st.last_cpu,
                     (unsigned long long)(st.nsec_since_block / 1000000),
                     (unsigned long long)(st.sutime / 1000000));
                emit_blocked(o, fd, &st);
                sb_lit(o, "}");
            }
            st.tid++;
        }
        close(fd);
    }
    sb_f(o, "],\"count\":%d", count);
}

static void op_sysinfo(sb_t *o)
{
    struct utsname u;
    struct stat ps;
    struct timespec ts;
    unsigned long long total = 0, freemem = 0;
    char *strs = SYSPAGE_ENTRY(strings)->data;
    struct asinfo_entry *as = SYSPAGE_ENTRY(asinfo);
    uname(&u);
    clock_gettime(CLOCK_MONOTONIC, &ts);
    for (unsigned i = 0; i < _syspage_ptr->asinfo.entry_size / sizeof(struct asinfo_entry); i++)
        if (!strcmp(strs + as[i].name, "ram")) total += as[i].end - as[i].start + 1;
    if (stat("/proc", &ps) == 0) freemem = (unsigned long long)ps.st_size;
    sb_lit(o, "\"sysinfo\":{\"sysname\":"); sb_str(o, u.sysname);
    sb_lit(o, ",\"nodename\":"); sb_str(o, u.nodename);
    sb_lit(o, ",\"release\":"); sb_str(o, u.release);
    sb_lit(o, ",\"version\":"); sb_str(o, u.version);
    sb_lit(o, ",\"machine\":"); sb_str(o, u.machine);
    sb_f(o, ",\"cpus\":%u,\"uptime_s\":%lld,\"ram_total_kb\":%llu,\"ram_free_kb\":%llu,"
            "\"cpu_mhz\":%u}",
         _syspage_ptr->num_cpu, (long long)ts.tv_sec, total / 1024, freemem / 1024,
         SYSPAGE_ENTRY(cpuinfo)[0].speed);
}

/* run a shell command, capture merged output, kill after timeout_ms */
static int run_cmd(const char *cmd, int timeout_ms, sb_t *out, int *status)
{
    int pf[2];
    pid_t pid;
    struct timespec t0, t1;
    if (pipe(pf) < 0) return -1;
    pid = fork();
    if (pid < 0) { close(pf[0]); close(pf[1]); return -1; }
    if (pid == 0) {
        close(pf[0]);
        dup2(pf[1], 1); dup2(pf[1], 2);
        close(pf[1]);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) { dup2(nul, 0); close(nul); }
        execl("/proc/boot/sh", "sh", "-c", cmd, (char *)NULL);
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    close(pf[1]);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        struct pollfd p = { pf[0], POLLIN, 0 };
        char buf[4096];
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long el = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        if (el >= timeout_ms) { kill(pid, SIGKILL); *status = -9; break; }
        int r = poll(&p, 1, (int)(timeout_ms - el));
        if (r <= 0) continue;
        ssize_t k = read(pf[0], buf, sizeof buf);
        if (k <= 0) break;
        if (out->n < CAP_OUT) sb_raw(out, buf, (size_t)k);
    }
    close(pf[0]);
    {
        int ws = 0;
        waitpid(pid, &ws, 0);
        if (*status != -9) *status = WIFEXITED(ws) ? WEXITSTATUS(ws) : -WTERMSIG(ws);
    }
    return 0;
}

static void op_exec(const char *req, sb_t *o)
{
    char cmd[2048];
    int status = 0, to = (int)req_int(req, "timeout_ms", 10000);
    sb_t out = {0};
    if (!g_write_ok) { sb_lit(o, "\"error\":\"exec disabled, start sonded with -w\""); return; }
    if (!req_str(req, "cmd", cmd, sizeof cmd)) { sb_lit(o, "\"error\":\"missing cmd\""); return; }
    if (to > 60000) to = 60000;
    run_cmd(cmd, to, &out, &status);
    sb_lit(o, "\"exit\":");
    sb_f(o, "%d,\"output\":", status);
    sb_str(o, out.p ? out.p : "");
    free(out.p);
}

static void op_slog(const char *req, sb_t *o)
{
    long want = req_int(req, "lines", 40);
    char flt[96] = "";
    int status = 0;
    sb_t out = {0};
    char **lines = NULL;
    size_t nl = 0, cap = 0, start;
    req_str(req, "filter", flt, sizeof flt);
    run_cmd("slog2info", 8000, &out, &status);
    if (out.p) {
        char *p = out.p, *e;
        while (*p) {
            e = strchr(p, '\n');
            if (e) *e = 0;
            if (!flt[0] || strstr(p, flt)) {
                if (nl == cap) { cap = cap ? cap * 2 : 256; lines = realloc(lines, cap * sizeof *lines); }
                lines[nl++] = p;
            }
            if (!e) break;
            p = e + 1;
        }
    }
    start = nl > (size_t)want ? nl - (size_t)want : 0;
    sb_f(o, "\"total\":%zu,\"lines\":[", nl);
    for (size_t i = start; i < nl; i++) {
        if (i > start) sb_lit(o, ",");
        sb_str(o, lines[i]);
    }
    sb_lit(o, "]");
    free(lines);
    free(out.p);
}

static void op_resmgrs(const char *req, sb_t *o)
{
    DIR *d;
    struct dirent *e;
    char flt[96] = "", path[320];
    int first = 1;
    req_str(req, "path", flt, sizeof flt);
    load_names();
    sb_lit(o, "\"resmgrs\":[");
    d = opendir(flt[0] ? flt : "/dev");
    while (d && (e = readdir(d))) {
        struct stat s;
        const char *kind;
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", flt[0] ? flt : "/dev", e->d_name);
        if (lstat(path, &s) != 0) continue;
        kind = S_ISCHR(s.st_mode) ? "char" : S_ISBLK(s.st_mode) ? "block" : S_ISDIR(s.st_mode) ? "dir" :
               S_ISLNK(s.st_mode) ? "link" : S_ISSOCK(s.st_mode) ? "sock" : S_ISFIFO(s.st_mode) ? "fifo" :
               S_ISNAM(s.st_mode) ? "name" : "other";
        struct _server_info si;
        int sfd, spid = 0, schid = 0;
        sfd = S_ISLNK(s.st_mode) ? -1 : open(path, O_RDONLY | O_NONBLOCK | O_NOCTTY);
        if (sfd >= 0) {
            if (ConnectServerInfo(0, sfd, &si) == sfd) { spid = si.pid; schid = si.chid; }
            close(sfd);
        }
        if (!first) sb_lit(o, ",");
        first = 0;
        sb_lit(o, "{\"path\":"); sb_str(o, path);
        sb_f(o, ",\"type\":\"%s\",\"mode\":\"%o\",\"uid\":%d,\"gid\":%d,\"server_pid\":%d,\"chid\":%d,\"server\":",
             kind, (unsigned)(s.st_mode & 07777), (int)s.st_uid, (int)s.st_gid, spid, schid);
        sb_str(o, name_of(spid));
        sb_lit(o, "}");
    }
    if (d) closedir(d);
    sb_lit(o, "]");
}

static void op_signal(const char *req, sb_t *o)
{
    long pid = req_int(req, "pid", 0), sig = req_int(req, "signal", SIGTERM);
    if (!g_write_ok) { sb_lit(o, "\"error\":\"signal disabled, start sonded with -w\""); return; }
    if (pid <= 1) { sb_lit(o, "\"error\":\"bad pid\""); return; }
    if (kill((pid_t)pid, (int)sig) != 0) { sb_f(o, "\"error\":\"kill: %s\"", strerror(errno)); return; }
    sb_f(o, "\"signalled\":%ld,\"signal\":%ld", pid, sig);
}

static void op_peek(const char *req, sb_t *o)
{
    long pid = req_int(req, "pid", 0), len = req_int(req, "len", 16);
    char addr[32] = "";
    unsigned char buf[256];
    int fd;
    ssize_t k;
    req_str(req, "addr", addr, sizeof addr);
    if (!g_write_ok) { sb_lit(o, "\"error\":\"peek disabled, start sonded with -w\""); return; }
    if (len < 1 || len > (long)sizeof buf) len = 16;
    fd = proc_open((pid_t)pid);
    if (fd < 0) { sb_lit(o, "\"error\":\"no such pid\""); return; }
    k = pread(fd, buf, (size_t)len, (off_t)strtoull(addr, NULL, 0));
    close(fd);
    if (k < 0) { sb_f(o, "\"error\":\"read: %s\"", strerror(errno)); return; }
    sb_lit(o, "\"hex\":\"");
    for (ssize_t i = 0; i < k; i++) sb_f(o, "%02x", buf[i]);
    sb_lit(o, "\"");
}

static void op_file(const char *req, sb_t *o)
{
    char path[256], buf[8192];
    sb_t out = {0};
    int fd;
    ssize_t k;
    if (!req_str(req, "path", path, sizeof path) || strstr(path, "..") ||
        (strncmp(path, "/proc/", 6) && strncmp(path, "/etc/", 5) && strncmp(path, "/data/", 6) && strncmp(path, "/tmp/", 5))) {
        sb_lit(o, "\"error\":\"path must be under /proc /etc /data /tmp\"");
        return;
    }
    fd = open(path, O_RDONLY);
    if (fd < 0) { sb_f(o, "\"error\":\"open: %s\"", strerror(errno)); return; }
    while ((k = read(fd, buf, sizeof buf)) > 0 && out.n < 65536) sb_raw(&out, buf, (size_t)k);
    close(fd);
    sb_lit(o, "\"content\":");
    sb_str(o, out.p ? out.p : "");
    free(out.p);
}

static void handle(const char *req, sb_t *o)
{
    char op[32] = "";
    req_str(req, "op", op, sizeof op);
    sb_lit(o, "{");
    if (!strcmp(op, "ping")) sb_lit(o, "\"ok\":true,\"pong\":true");
    else {
        size_t mark = o->n;
        sb_lit(o, "\"ok\":true,");
        if (!strcmp(op, "sysinfo")) op_sysinfo(o);
        else if (!strcmp(op, "processes")) op_processes(req, o);
        else if (!strcmp(op, "threads")) op_threads(req, o);
        else if (!strcmp(op, "slog")) op_slog(req, o);
        else if (!strcmp(op, "resmgrs")) op_resmgrs(req, o);
        else if (!strcmp(op, "exec")) op_exec(req, o);
        else if (!strcmp(op, "signal")) op_signal(req, o);
        else if (!strcmp(op, "file")) op_file(req, o);
        else if (!strcmp(op, "peek")) op_peek(req, o);
        else { o->n = mark; sb_lit(o, "\"ok\":false,\"error\":\"unknown op\""); }
        if (strstr(o->p + mark, "\"error\":") && !strstr(o->p + mark, "\"ok\":false"))
            memcpy(o->p + mark + 5, "false", 5);
    }
    sb_lit(o, "}\n");
}

static void *conn_main(void *arg)
{
    int fd = (int)(intptr_t)arg;
    char line[4096];
    size_t n = 0;
    for (;;) {
        char ch;
        ssize_t k = read(fd, &ch, 1);
        if (k <= 0) break;
        if (ch == '\n') {
            sb_t o = {0};
            line[n] = 0;
            n = 0;
            if (line[0]) {
                handle(line, &o);
                for (size_t off = 0; off < o.n;) {
                    ssize_t w = write(fd, o.p + off, o.n - off);
                    if (w <= 0) break;
                    off += (size_t)w;
                }
            }
            free(o.p);
        } else if (n + 1 < sizeof line) line[n++] = ch;
    }
    close(fd);
    return NULL;
}

int main(int argc, char **argv)
{
    int port = 7800, c, s, one = 1;
    struct sockaddr_in a;
    while ((c = getopt(argc, argv, "p:w")) != -1) {
        if (c == 'p') port = atoi(optarg);
        else if (c == 'w') g_write_ok = 1;
        else { fprintf(stderr, "usage: sonded [-p port] [-w]\n"); return 2; }
    }
    signal(SIGPIPE, SIG_IGN);
    s = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((unsigned short)port);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 8) < 0) { perror("sonded: bind"); return 1; }
    printf("sonded: listening on :%d (exec/signal %s)\n", port, g_write_ok ? "on" : "off");
    fflush(stdout);
    for (;;) {
        int fd = accept(s, NULL, NULL);
        pthread_t t;
        pthread_attr_t at;
        if (fd < 0) continue;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &at, conn_main, (void *)(intptr_t)fd) != 0) close(fd);
    }
}
