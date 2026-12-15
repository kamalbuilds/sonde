/* rtdemo: a small multi-priority QNX workload so the target has real scheduling structure to inspect.
 * Threads cover FIFO and RR, and block in REPLY, RECEIVE, MUTEX, CONDVAR, SEM and NANOSLEEP states. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <semaphore.h>
#include <sched.h>
#include <time.h>
#include <sys/neutrino.h>

static int g_chan_ctl, g_chan_act;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_cv_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static sem_t g_sem;

static void nap(long ms)
{
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* actuator: serves sensor-poll, takes 3 s per request, so the client sits in STATE_REPLY */
static void *actuator(void *a)
{
    char msg[16];
    (void)a;
    for (;;) {
        int rcvid = MsgReceive(g_chan_act, msg, sizeof msg, NULL);
        if (rcvid <= 0) continue;
        nap(3000);
        MsgReply(rcvid, 0, "ok", 3);
    }
    return NULL;
}

static void *sensor_poll(void *a)
{
    int coid = ConnectAttach(0, 0, g_chan_act, _NTO_SIDE_CHANNEL, 0);
    char rep[8];
    (void)a;
    for (;;) {
        MsgSend(coid, "read", 5, rep, sizeof rep);
        nap(200);
    }
    return NULL;
}

/* ctrl-loop: control-law thread, waits for a command message that never arrives while the bus is quiet */
static void *ctrl_loop(void *a)
{
    char msg[16];
    (void)a;
    for (;;) MsgReceive(g_chan_ctl, msg, sizeof msg, NULL);
    return NULL;
}

static void *watchdog(void *a)
{
    (void)a;
    for (;;) nap(500);
    return NULL;
}

static void *lock_holder(void *a)
{
    (void)a;
    pthread_mutex_lock(&g_lock);
    for (;;) nap(1000);
    return NULL;
}

static void *lock_waiter(void *a)
{
    (void)a;
    nap(300);
    pthread_mutex_lock(&g_lock);
    return NULL;
}

static void *event_wait(void *a)
{
    (void)a;
    pthread_mutex_lock(&g_cv_lock);
    for (;;) pthread_cond_wait(&g_cv, &g_cv_lock);
    return NULL;
}

static void *ipc_bridge(void *a)
{
    (void)a;
    for (;;) sem_wait(&g_sem);
    return NULL;
}

static void *telemetry(void *a)
{
    (void)a;
    for (;;) nap(250);
    return NULL;
}

static void spawn(const char *name, void *(*fn)(void *), int policy, int prio)
{
    pthread_attr_t at;
    struct sched_param sp = { .sched_priority = prio };
    pthread_t t;
    pthread_attr_init(&at);
    pthread_attr_setinheritsched(&at, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&at, policy);
    pthread_attr_setschedparam(&at, &sp);
    if (pthread_create(&t, &at, fn, NULL) != 0) { perror(name); return; }
    pthread_setname_np(t, name);
}

int main(void)
{
    g_chan_ctl = ChannelCreate(0);
    g_chan_act = ChannelCreate(0);
    sem_init(&g_sem, 0, 0);
    spawn("watchdog", watchdog, SCHED_FIFO, 90);
    spawn("ctrl-loop", ctrl_loop, SCHED_FIFO, 80);
    spawn("sensor-poll", sensor_poll, SCHED_FIFO, 70);
    spawn("lock-waiter", lock_waiter, SCHED_FIFO, 65);
    spawn("actuator", actuator, SCHED_FIFO, 60);
    spawn("ipc-bridge", ipc_bridge, SCHED_RR, 55);
    spawn("event-wait", event_wait, SCHED_RR, 52);
    spawn("telemetry", telemetry, SCHED_RR, 40);
    spawn("lock-holder", lock_holder, SCHED_FIFO, 30);
    printf("rtdemo: 9 threads up, pid %d\n", getpid());
    fflush(stdout);
    for (;;) pause();
}
