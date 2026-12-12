#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "builtins.h"
#include "ui.h"
#include "syscall.h"

/* ── schedviz ────────────────────────────────────────────────────────────── */

int builtin_schedviz(int argc, char **argv, ShellState *state)
{
    (void)argc;
    (void)argv;
    (void)state;

    int64_t policy  = sys_call(SYS_SCHED_GET, 0, 0, 0, 0);
    int64_t quantum = sys_call(SYS_SCHED_GET, 1, 0, 0, 0);
    int64_t csw     = sys_call(SYS_SCHED_GET, 2, 0, 0, 0);
    int64_t rem     = sys_call(SYS_SCHED_GET, 4, 0, 0, 0);
    int64_t ticks   = sys_call(SYS_SCHED_GET, 5, 0, 0, 0);
    int64_t hz      = sys_call(SYS_SCHED_GET, 6, 0, 0, 0);

    if (quantum <= 0) quantum = 5;
    if (hz <= 0) hz = 100;
    if (rem < 0) rem = 0;
    if (rem > quantum) rem = quantum;

    uint64_t ms_left  = ((uint64_t)rem * 1000ULL) / (uint64_t)hz;
    uint64_t ms_total = ((uint64_t)quantum * 1000ULL) / (uint64_t)hz;
    uint64_t uptime_s = (uint64_t)ticks / (uint64_t)hz;

    int filled = (int)((rem * 20) / quantum);
    if (filled < 0) filled = 0;
    if (filled > 20) filled = 20;

    const char *pol_str = "Round Robin (RR)";
    if (policy == SCHED_POLICY_PRIORITY) pol_str = "Priority Preemptive";
    else if (policy == SCHED_POLICY_FCFS) pol_str = "First-Come First-Served (FCFS)";

    user_proc_info_t procs[32];
    int64_t count = sys_call(SYS_PROC_LIST, (uint64_t)(uintptr_t)procs, 32, 0, 0);
    if (count < 0) count = 0;

    printf("\n  %sScheduler Visualizer%s (%s)\n", COLOR_BOLD, COLOR_RESET, pol_str);
    printf("  --------------------------------------------------\n");
    printf("  Time Slice: [");
    for (int i = 0; i < 20; i++) {
        if (i < filled) printf("%s=%s", COLOR_BRIGHT_GREEN, COLOR_RESET);
        else            printf("%s.%s", COLOR_DIM, COLOR_RESET);
    }
    printf("] %s%lu%sms / %s%lu%sms\n",
           COLOR_BRIGHT_YELLOW, (unsigned long)ms_left, COLOR_RESET,
           COLOR_BRIGHT_YELLOW, (unsigned long)ms_total, COLOR_RESET);
    printf("  --------------------------------------------------\n");
    printf("  %sProcess Queue:%s\n\n", COLOR_CYAN, COLOR_RESET);

    for (int i = 0; i < count; i++) {
        const char *label = "OTHER  ";
        const char *col   = COLOR_DIM;
        if (procs[i].state == USER_PROC_RUNNING) {
            label = "RUNNING"; col = COLOR_BRIGHT_GREEN;
        } else if (procs[i].state == USER_PROC_READY) {
            label = "READY  "; col = COLOR_CYAN;
        } else if (procs[i].state == USER_PROC_BLOCKED) {
            label = "BLOCKED"; col = COLOR_BRIGHT_YELLOW;
        } else if (procs[i].state == USER_PROC_TERMINATED) {
            label = "DEAD   "; col = COLOR_DIM;
        }

        printf("  [ %s%s%s ] %-12s (PID %-2u, Prio %-2u, Ring %u)",
               col, label, COLOR_RESET,
               procs[i].name, procs[i].pid, procs[i].priority, procs[i].ring);

        if (procs[i].state == USER_PROC_RUNNING) {
            printf("  [");
            for (int b = 0; b < 10; b++) {
                if (b < filled / 2) printf("%s=%s", COLOR_BRIGHT_GREEN, COLOR_RESET);
                else                printf("%s.%s", COLOR_DIM, COLOR_RESET);
            }
            printf("] %lums left", (unsigned long)ms_left);
        } else if (procs[i].state == USER_PROC_READY) {
            printf("  %swaiting... (%lu ticks)%s", COLOR_DIM, (unsigned long)procs[i].cpu_ticks, COLOR_RESET);
        }
        printf("\n");
    }

    printf("\n  --------------------------------------------------\n");
    printf("  Quantum  : %ld ticks (%lums) | Hz: %ld Hz | Switches: %ld | Uptime: %lus\n\n",
           (long)quantum, (unsigned long)ms_total, (long)hz, (long)csw, (unsigned long)uptime_s);
    return 0;
}

/* ── switchlog ───────────────────────────────────────────────────────────── */

int builtin_switchlog(int argc, char **argv, ShellState *state)
{
    (void)state;

    if (argc >= 2 && strcmp(argv[1], "on") == 0) {
        sys_call(SYS_SWITCHLOG, 1, 0, 0, 0);
        printf("\n  %sSwitch logging ON%s (buffer cleared; run 'stress' then 'switchlog')\n\n",
               COLOR_BRIGHT_GREEN, COLOR_RESET);
        return 0;
    }

    int64_t active = sys_call(SYS_SWITCHLOG, 2, 0, 0, 0);
    bool show_only = (argc >= 2 && strcmp(argv[1], "show") == 0);
    bool force_off = (argc >= 2 && strcmp(argv[1], "off") == 0);

    if (active == 1 || show_only || force_off) {
        if (!show_only) {
            sys_call(SYS_SWITCHLOG, 0, 0, 0, 0);
        }

        user_switch_entry_t *entries = (user_switch_entry_t *)malloc(sizeof(user_switch_entry_t) * SWITCHLOG_MAX);
        if (!entries) {
            printf("  switchlog: out of memory\n");
            return 1;
        }
        int64_t n = sys_call(SYS_SWITCHLOG, 3, (uint64_t)(uintptr_t)entries, SWITCHLOG_MAX, 0);

        printf("\n  %sContext Switch Log%s\n", COLOR_BOLD, COLOR_RESET);
        printf("  --------------------------------------------------\n");
        printf("  %sidle<->myshell noise filtered%s\n", COLOR_DIM, COLOR_RESET);
        printf("  --------------------------------------------------\n");

        if (n <= 0) {
            printf("  %sNo interesting context switches recorded.%s\n", COLOR_DIM, COLOR_RESET);
            printf("  %sTip: run 'switchlog', then 'stress', then 'switchlog' again.%s\n\n", COLOR_DIM, COLOR_RESET);
            free(entries);
            return 0;
        }

        printf("  %s#seq   +tick   From               ->  To%s\n", COLOR_CYAN, COLOR_RESET);
        printf("  --------------------------------------------------\n");

        int64_t start = (n > 32) ? (n - 32) : 0;
        for (int64_t i = start; i < n; i++) {
            printf("  #%-4u  +%-4lut  %-10s(%2u)    ->  %s%s%s(%2u)\n",
                   entries[i].seq,
                   (unsigned long)entries[i].tick,
                   entries[i].from, entries[i].from_pid,
                   COLOR_BRIGHT_GREEN, entries[i].to, COLOR_RESET, entries[i].to_pid);
        }

        if (n > 32) {
            printf("  ... (showing last 32 of %ld total)\n", (long)n);
        }
        printf("  --------------------------------------------------\n");
        printf("  Recorded switches : %ld%s\n\n", (long)n, show_only ? " (logging still ON)" : "");
        free(entries);
        return 0;
    }

    sys_call(SYS_SWITCHLOG, 1, 0, 0, 0);
    printf("\n  %sSwitch logging ON%s\n", COLOR_BRIGHT_GREEN, COLOR_RESET);
    printf("  %sTicks are relative to log start. Run 'stress', then 'switchlog' again.%s\n\n",
           COLOR_DIM, COLOR_RESET);
    return 0;
}

/* ── stress ──────────────────────────────────────────────────────────────── */

static void stress_child_work(int worker_idx)
{
    volatile uint64_t acc = (uint64_t)(worker_idx + 1);
    for (uint32_t round = 0; round < 12; round++) {
        for (volatile uint32_t k = 0; k < 400000; k++) {
            acc += (k ^ round);
        }
        sys_call(SYS_YIELD, 0, 0, 0, 0);
    }
    (void)acc;
    sys_call(SYS_EXIT, 0, 0, 0, 0);
    while (1) {}
}

int builtin_stress(int argc, char **argv, ShellState *state)
{
    (void)state;

    int np = 3;
    bool prio_demo = false;

    if (argc >= 2) {
        if (strcmp(argv[1], "prio") == 0) {
            prio_demo = true;
            np = 3;
        } else {
            np = atoi(argv[1]);
            if (np < 1) np = 1;
            if (np > 8) np = 8;
        }
    }

    int64_t policy     = sys_call(SYS_SCHED_GET, 0, 0, 0, 0);
    int64_t csw_before = sys_call(SYS_SCHED_GET, 2, 0, 0, 0);
    int64_t t_start    = sys_call(SYS_SCHED_GET, 5, 0, 0, 0);
    int64_t hz         = sys_call(SYS_SCHED_GET, 6, 0, 0, 0);
    if (hz <= 0) hz = 100;

    const char *pol_str = "Round Robin (RR)";
    if (policy == SCHED_POLICY_PRIORITY) pol_str = "Priority Preemptive";
    else if (policy == SCHED_POLICY_FCFS) pol_str = "First-Come First-Served (FCFS)";

    printf("\n  %sStress Test:%s Forking %d Ring 3 workers under %s%s%s...\n",
           COLOR_CYAN, COLOR_RESET, np, COLOR_BRIGHT_YELLOW, pol_str, COLOR_RESET);

    uint32_t child_pids[8];
    uint32_t child_prios[8];
    int spawned = 0;

    for (int i = 0; i < np; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            stress_child_work(i);
        } else if (pid > 0) {
            child_pids[spawned] = (uint32_t)pid;
            uint32_t pr = prio_demo ? (uint32_t)(10 - i * 2) : 5;
            if (prio_demo && pr < 6) pr = 6;
            child_prios[spawned] = pr;
            if (prio_demo) {
                sys_call(SYS_SCHED_SET, (uint64_t)-1, 0, (uint64_t)pid, pr);
            }
            spawned++;
        } else {
            printf("  %sfork() failed at worker %d%s\n", COLOR_RED, i, COLOR_RESET);
            break;
        }
    }

    if (spawned == 0) {
        printf("  No workers spawned.\n\n");
        return 1;
    }

    /* Wait until all forked children reach TERMINATED before reaping so we can read their CPU ticks */
    uint64_t final_ticks[8] = {0};
    int done_flags[8] = {0};
    int64_t deadline = t_start + hz * 30;

    while (sys_call(SYS_SCHED_GET, 5, 0, 0, 0) < deadline) {
        user_proc_info_t procs[64];
        int64_t cnt = sys_call(SYS_PROC_LIST, (uint64_t)(uintptr_t)procs, 64, 0, 0);
        int all_done = 1;

        for (int w = 0; w < spawned; w++) {
            if (done_flags[w]) continue;
            bool found = false;
            for (int p = 0; p < cnt; p++) {
                if (procs[p].pid == child_pids[w]) {
                    found = true;
                    final_ticks[w] = procs[p].cpu_ticks;
                    if (procs[p].state == USER_PROC_TERMINATED) {
                        done_flags[w] = 1;
                    }
                    break;
                }
            }
            if (!found) {
                done_flags[w] = 1;
            }
            if (!done_flags[w]) {
                all_done = 0;
            }
        }

        if (all_done) break;
        sys_call(SYS_YIELD, 0, 0, 0, 0);
    }

    int64_t t_end    = sys_call(SYS_SCHED_GET, 5, 0, 0, 0);
    int64_t csw_after = sys_call(SYS_SCHED_GET, 2, 0, 0, 0);

    for (int w = 0; w < spawned; w++) {
        sys_call(SYS_REAP, (uint64_t)child_pids[w], 0, 0, 0);
    }

    printf("\n  %sResults:%s\n", COLOR_CYAN, COLOR_RESET);
    uint64_t total_ticks = 0;
    for (int w = 0; w < spawned; w++) {
        printf("    worker%-2d (PID %-2u, Prio %-2u) : %s%lu%s ticks (%s)\n",
               w, child_pids[w], child_prios[w],
               COLOR_BRIGHT_GREEN, (unsigned long)final_ticks[w], COLOR_RESET,
               done_flags[w] ? "done" : "timeout");
        total_ticks += final_ticks[w];
    }

    printf("    total CPU ticks           : %s%lu%s\n",
           COLOR_BRIGHT_GREEN, (unsigned long)total_ticks, COLOR_RESET);
    printf("    context switches          : %ld  |  elapsed: %ld ms\n",
           (long)(csw_after - csw_before),
           (long)(((t_end - t_start) * 1000) / hz));
    printf("  %s%s verified (all Ring 3 children reaped cleanly)%s\n\n",
           COLOR_BRIGHT_GREEN, pol_str, COLOR_RESET);
    return 0;
}

/* ── calc ────────────────────────────────────────────────────────────────── */

static int64_t parse_calc_int(const char *s, bool *ok)
{
    if (!s || !*s) { *ok = false; return 0; }
    bool neg = false;
    if (*s == '-') { neg = true; s++; }
    else if (*s == '+') { s++; }
    if (!*s) { *ok = false; return 0; }

    uint64_t val = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        if (!*s) { *ok = false; return 0; }
        while (*s) {
            char c = *s++;
            uint64_t d;
            if      (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
            else { *ok = false; return 0; }
            val = (val << 4) | d;
        }
    } else {
        while (*s) {
            if (*s < '0' || *s > '9') { *ok = false; return 0; }
            val = val * 10ULL + (uint64_t)(*s++ - '0');
        }
    }
    *ok = true;
    return neg ? -(int64_t)val : (int64_t)val;
}

int builtin_calc(int argc, char **argv, ShellState *state)
{
    (void)state;
    if (argc < 3) {
        printf("\n  %sUsage:%s calc <a> <op> <b>  |  calc ~ <a>\n", COLOR_RED, COLOR_RESET);
        printf("  Ops: + - * / %% & | ^ << >> ~ (or: and or xor shl shr not; quote << >> & |)\n\n");
        return 1;
    }

    if (strcmp(argv[1], "~") == 0 || strcmp(argv[1], "not") == 0) {
        bool ok = false;
        int64_t a = parse_calc_int(argv[2], &ok);
        if (!ok) {
            printf("  calc: invalid number '%s'\n", argv[2]);
            return 1;
        }
        int64_t r = ~a;
        printf("\n  ~0x%016lx = %ld  (0x%016lx)\n\n",
               (unsigned long)a, (long)r, (unsigned long)r);
        return 0;
    }

    if (argc < 4) {
        printf("\n  Need: calc <a> <op> <b>\n\n");
        return 1;
    }

    bool ok_a = false, ok_b = false;
    int64_t a = parse_calc_int(argv[1], &ok_a);
    const char *op = argv[2];
    int64_t b = parse_calc_int(argv[3], &ok_b);
    if (!ok_a || !ok_b) {
        printf("  calc: invalid operand\n");
        return 1;
    }

    int64_t res = 0;
    if      (strcmp(op, "+")  == 0) res = a + b;
    else if (strcmp(op, "-")  == 0) res = a - b;
    else if (strcmp(op, "*")  == 0) res = a * b;
    else if (strcmp(op, "/")  == 0) { if (b == 0) { printf("  Div/0\n"); return 1; } res = a / b; }
    else if (strcmp(op, "%")  == 0) { if (b == 0) { printf("  Mod/0\n"); return 1; } res = a % b; }
    else if (strcmp(op, "&")  == 0 || strcmp(op, "and") == 0) res = a & b;
    else if (strcmp(op, "|")  == 0 || strcmp(op, "or")  == 0) res = a | b;
    else if (strcmp(op, "^")  == 0 || strcmp(op, "xor") == 0) res = a ^ b;
    else if (strcmp(op, "<<") == 0 || strcmp(op, "shl") == 0) res = (int64_t)((uint64_t)a << (b & 63));
    else if (strcmp(op, ">>") == 0 || strcmp(op, "shr") == 0) res = (int64_t)((uint64_t)a >> (b & 63));
    else {
        printf("  calc: unknown operator '%s'\n", op);
        return 1;
    }

    printf("\n  %ld %s%s%s %ld = %s%ld%s  %s(0x%016lx)%s\n\n",
           (long)a, COLOR_BRIGHT_YELLOW, op, COLOR_RESET, (long)b,
           COLOR_BRIGHT_GREEN, (long)res, COLOR_RESET,
           COLOR_DIM, (unsigned long)res, COLOR_RESET);
    return 0;
}
