// pmu: count a command's user-space cycles and instructions, or sample
// where it spends them, with the CPU's counters (no perf tool needed;
// perf_event_paranoid 2 allows it for one's own children).
//   pmu stat CMD...         "CYCLES Mcyc INSTRUCTIONS Mins", the command,
//                           its children and threads included
//   pmu record OUT CMD...   sample user instruction addresses every 100k
//                           cycles, threads included: "PID ADDR" lines
//                           (hex address), and "mmap PID ADDR LEN OFF PATH"
//                           for each executable mapping (for prof.py)
//   cc -O2 -o pmu cc/corpus/pmu.c
#define _GNU_SOURCE
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int openev(struct perf_event_attr *a, pid_t pid, int cpu)
{
    return (int)syscall(SYS_perf_event_open, a, pid, cpu, -1, 0);
}

// start CMD stopped before exec, so the counters can attach first
static pid_t spawn(char **argv, int *go)
{
    int p[2];
    if (pipe(p)) exit(1);
    pid_t pid = fork();
    if (!pid) {
        char c;
        close(p[1]);
        if (read(p[0], &c, 1) != 1) _exit(127);
        execvp(argv[0], argv);
        perror(argv[0]);
        _exit(127);
    }
    close(p[0]);
    *go = p[1];
    return pid;
}

static int finish(pid_t pid)
{
    int st;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

static int stat(char **argv)
{
    int go;
    pid_t pid = spawn(argv, &go);
    struct perf_event_attr a;
    memset(&a, 0, sizeof a);
    a.size = sizeof a;
    a.type = PERF_TYPE_HARDWARE;
    a.disabled = 1;
    a.enable_on_exec = 1;
    a.inherit = 1;
    a.exclude_kernel = 1;
    a.exclude_hv = 1;
    a.config = PERF_COUNT_HW_CPU_CYCLES;
    int fc = openev(&a, pid, -1);
    a.config = PERF_COUNT_HW_INSTRUCTIONS;
    int fi = openev(&a, pid, -1);
    if (fc < 0 || fi < 0) { perror("perf_event_open"); return 1; }
    if (write(go, "x", 1) != 1) return 1;
    int r = finish(pid);
    uint64_t c = 0, i = 0;
    if (read(fc, &c, 8) != 8 || read(fi, &i, 8) != 8) return 1;
    printf("%.1f Mcyc %.1f Mins\n", (double)c / 1e6, (double)i / 1e6);
    return r;
}

// one sampling event per CPU, following the command's threads
static int record(char *out, char **argv)
{
    FILE *o = fopen(out, "w");
    if (!o) { perror(out); return 1; }
    int go;
    pid_t pid = spawn(argv, &go);
    int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu > 256) ncpu = 256;
    int fd[256];
    uint8_t *buf[256];
    size_t pg = (size_t)sysconf(_SC_PAGESIZE), np = 64, len = (np + 1) * pg;
    struct perf_event_attr a;
    memset(&a, 0, sizeof a);
    a.size = sizeof a;
    a.type = PERF_TYPE_HARDWARE;
    a.config = PERF_COUNT_HW_CPU_CYCLES;
    a.sample_period = 100000;
    a.sample_type = PERF_SAMPLE_IP | PERF_SAMPLE_TID;
    a.disabled = 1;
    a.enable_on_exec = 1;
    a.inherit = 1;
    a.exclude_kernel = 1;
    a.exclude_hv = 1;
    a.mmap = 1;
    a.watermark = 1;
    a.wakeup_watermark = (uint32_t)(np * pg / 2);
    for (int c = 0; c < ncpu; c++) {
        fd[c] = openev(&a, pid, c);
        if (fd[c] < 0) { perror("perf_event_open"); return 1; }
        buf[c] = mmap(0, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd[c], 0);
        if (buf[c] == MAP_FAILED) { perror("mmap"); return 1; }
    }
    if (write(go, "x", 1) != 1) return 1;
    uint64_t tail[256] = {0};
    long n = 0;
    for (int done = 0; !done;) {
        done = waitpid(pid, 0, WNOHANG) == pid;
        for (int c = 0; c < ncpu; c++) {
            struct perf_event_mmap_page *h = (void *)buf[c];
            uint8_t *data = buf[c] + pg;
            size_t dsz = np * pg;
            uint64_t head = __atomic_load_n(&h->data_head, __ATOMIC_ACQUIRE);
            while (tail[c] < head) {
                struct perf_event_header eh;
                uint8_t rec[4096];
                for (size_t k = 0; k < sizeof eh; k++) ((uint8_t *)&eh)[k] = data[(tail[c] + k) % dsz];
                size_t sz = eh.size < sizeof rec ? eh.size : sizeof rec;
                for (size_t k = 0; k < sz; k++) rec[k] = data[(tail[c] + k) % dsz];
                if (eh.type == PERF_RECORD_SAMPLE) {
                    uint64_t ip;
                    uint32_t spid;
                    memcpy(&ip, rec + sizeof eh, 8);
                    memcpy(&spid, rec + sizeof eh + 8, 4);
                    fprintf(o, "%u %llx\n", spid, (unsigned long long)ip);
                    n++;
                } else if (eh.type == PERF_RECORD_MMAP) {
                    // pid, tid, addr, len, pgoff, filename
                    uint64_t addr, mlen, off;
                    uint32_t mpid;
                    memcpy(&mpid, rec + sizeof eh, 4);
                    memcpy(&addr, rec + sizeof eh + 8, 8);
                    memcpy(&mlen, rec + sizeof eh + 16, 8);
                    memcpy(&off, rec + sizeof eh + 24, 8);
                    rec[sz - 1] = 0;
                    fprintf(o, "mmap %u %llx %llx %llx %s\n", mpid, (unsigned long long)addr,
                            (unsigned long long)mlen, (unsigned long long)off, (char *)rec + sizeof eh + 32);
                }
                tail[c] += eh.size;
            }
            __atomic_store_n(&h->data_tail, tail[c], __ATOMIC_RELEASE);
        }
        if (!done) usleep(2000);
    }
    fclose(o);
    fprintf(stderr, "%ld samples\n", n);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 3 && !strcmp(argv[1], "stat")) return stat(argv + 2);
    if (argc >= 4 && !strcmp(argv[1], "record")) return record(argv[2], argv + 3);
    fprintf(stderr, "usage: pmu stat CMD... | pmu record OUT CMD...\n");
    return 2;
}
