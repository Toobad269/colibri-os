/* scan TARGET [PORTS] -- who is there, which doors (ports) are open.  Needs sudo.

     sudo scan 192.168.1.20              the usual ports of one computer
     sudo scan 192.168.1.20 1-1024       a range;  22,80,443  a list;  all  = 1-65535
     sudo scan 192.168.1.0/24            who answers in the whole network
     sudo scan 192.168.1.0/24 22,80      ... and those ports on everyone who answered

   open     something listens there
   closed   the computer answered: nobody listens there
   silent   no answer at all: a firewall swallows it (or nobody is there) */
#include "nethelp.h"
#include <time.h>
#include "common.h"

static const int common[] = { 21, 22, 23, 25, 53, 80, 110, 111, 135, 139, 143, 161, 389, 443, 445, 465, 514, 587, 623,
    636, 873, 993, 995, 1433, 1521, 1723, 1883, 2049, 2222, 3000, 3306, 3389, 5060, 5432, 5900, 5985, 6379, 8000, 8080,
    8443, 8883, 9000, 9100, 9200, 10000, 27017, 0 };

typedef struct { unsigned ip; int port, id, result; long started; } Job;
static Job *jobs;
static int njobs;


/* run every job: at most 64 knocks at once, 1.5 s for an answer */
static void run_jobs(void) {
    int next = 0, busy = 0, done = 0, last_pct = -1;
    while (done < njobs) {
        while (busy < 64 && next < njobs) {
            Job *j = &jobs[next++];
            j->id = c_probe_start(j->ip, j->port);
            if (j->id == -C_EAGAIN) { next--; break; }
            if (j->id < 0) { j->result = 3; done++; continue; }
            j->started = now_ms(); j->result = 0; busy++;
        }
        usleep(10000);
        for (int i = 0; i < next; i++) {
            Job *j = &jobs[i];
            int r;
            if (j->result || j->id < 0) continue;
            r = c_probe_result(j->id);
            if (r == 0 && now_ms() - j->started < 1500) continue;
            j->result = r ? r : 3;                  /* 1 open, 2 closed, 3 silent */
            busy--; done++;
        }
        if (on_screen && njobs > 200) {
            int pct = done * 100 / njobs;
            if (pct != last_pct) { fprintf(stderr, "\r%s%d %%%s", col(C_DIM), pct, col(C_OFF)); last_pct = pct; }
        }
    }
    if (on_screen && njobs > 200) fprintf(stderr, "\r      \r");
}

static int parse_ports(const char *s, int *out, int max) {
    int n = 0;
    if (!strcmp(s, "all")) { for (int p = 1; p <= 65535 && n < max; p++) out[n++] = p; return n; }
    while (*s) {
        char *e;
        long lo = strtol(s, &e, 10), hi;
        if (e == s || lo < 1 || lo > 65535) return -1;
        hi = lo;
        if (*e == '-') { s = e + 1; hi = strtol(s, &e, 10); if (e == s || hi < lo || hi > 65535) return -1; }
        for (long p = lo; p <= hi && n < max; p++) out[n++] = (int)p;
        if (*e == ',') e++;
        else if (*e) return -1;
        s = e;
    }
    return n;
}

int main(int argc, char **argv) {
    unsigned ip, mask = 0xFFFFFFFFu;
    int *ports, np = 0, hosts, alive = 0;
    long t0;
    cmd_start(argc, argv);
    if (argc < 2) { fail("what? e.g. sudo scan 192.168.1.20  or  sudo scan 192.168.1.0/24"); return 2; }
    if (!have_sudo()) { fail("knocking on ports needs sudo: sudo scan %s", argv[1]); return 2; }
    ports = malloc(sizeof(int) * 65536);
    jobs = malloc(sizeof(Job) * 65536);
    if (!ports || !jobs) { fail("not enough memory"); return 1; }
    if (argc > 2 && (np = parse_ports(argv[2], ports, 65535)) <= 0) { fail("ports: 22  or  1-1024  or  22,80,443  or  all"); return 2; }
    if (!c_parse_ip(argv[1], &ip, &mask)) { if (!net_resolve(argv[1], &ip)) return 2; mask = 0xFFFFFFFFu; }
    hosts = (int)(~mask) + 1;
    if (mask_bits(mask) < 20) { fail("at most 4096 addresses at once (/20)"); return 2; }
    t0 = now_ms();
    if (hosts > 1) {                                /* 1: who is there? */
        unsigned base = ip & mask;
        for (int h = 1; h < hosts - 1; h++) { jobs[njobs].ip = base + (unsigned)h; jobs[njobs].port = 0; njobs++; }
        printf("who answers in %s/%d ...\n", c_ip_text(base), mask_bits(mask));
        run_jobs();
        for (int i = 0; i < njobs; i++)
            if (jobs[i].result == 1) { printf("  %s%s%s is there\n", col(C_OK), c_ip_text(jobs[i].ip), col(C_OFF)); alive++; }
        printf("%d of %d answered a ping (%.1f s)%s\n", alive, njobs, (now_ms() - t0) / 1000.0,
               alive < njobs ? " -- computers that ignore pings do not show up" : "");
        if (!np) return 0;
        {                                           /* 2: their ports */
            int k = 0;
            unsigned *who = malloc(sizeof(unsigned) * (size_t)alive + 4);
            for (int i = 0; i < njobs; i++) if (jobs[i].result == 1) who[k++] = jobs[i].ip;
            for (int a = 0; a < k; a++) {
                njobs = 0;
                for (int i = 0; i < np; i++) { jobs[njobs].ip = who[a]; jobs[njobs].port = ports[i]; njobs++; }
                run_jobs();
                printf("\n%s%s%s\n", col(C_FOLDER), c_ip_text(who[a]), col(C_OFF));
                for (int i = 0; i < njobs; i++)
                    if (jobs[i].result == 1) printf("  %5d/tcp  open  %s\n", jobs[i].port, service_name(jobs[i].port));
            }
        }
        return 0;
    }
    if (!np) for (; common[np]; np++) ports[np] = common[np];
    for (int i = 0; i < np; i++) { jobs[njobs].ip = ip; jobs[njobs].port = ports[i]; njobs++; }
    printf("%d ports of %s ...\n", np, c_ip_text(ip));
    run_jobs();
    {
        int open = 0, closed = 0, silent = 0;
        for (int i = 0; i < njobs; i++) {
            if (jobs[i].result == 1) { printf("  %s%5d/tcp  open%s   %s\n", col(C_OK), jobs[i].port, col(C_OFF), service_name(jobs[i].port)); open++; }
            else if (jobs[i].result == 2) closed++;
            else silent++;
        }
        printf("%d open, %d closed, %d silent (%.1f s)\n", open, closed, silent, (now_ms() - t0) / 1000.0);
        if (silent == njobs) printf("%sno answer at all: a firewall, or nobody at that address%s\n", col(C_DIM), col(C_OFF));
    }
    return 0;
}
