#include "process/process.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "memory/heap.h"
#include "arch/x86_64/gdt.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/pit.h"
#include "core/kprintf.h"
#include "fs/fs.h"
#include "exec/elf_loader.h"
#include "string.h"
#include "ansi_colors.h"

extern void enter_user_mode(uint64_t rip, uint64_t user_rsp, uint64_t rdi_arg, uint64_t rsi_arg);

static process_t process_table[MAX_PROCESSES];
static process_t *current_proc = NULL;
static uint32_t   next_pid = 1;

static int        current_policy = SCHED_POLICY_RR;
static uint64_t   current_quantum = DEFAULT_QUANTUM;
static uint64_t   stat_decisions = 0;
static uint64_t   stat_context_switches = 0;

static user_switch_entry_t switchlog_buf[SWITCHLOG_MAX];
static uint32_t switchlog_head       = 0;
static uint32_t switchlog_count      = 0;
static uint32_t switchlog_seq        = 0;
static uint64_t switchlog_start_tick = 0;
static bool     switchlog_enabled    = false;

static void record_context_switch(process_t *from, process_t *to) {
    if (!switchlog_enabled || !from || !to) return;
    /* Filter out idle <-> PID 1 shell noise so workload switches stand out */
    if ((from->pid == 0 && to->pid == 1) || (from->pid == 1 && to->pid == 0)) {
        return;
    }
    user_switch_entry_t *e = &switchlog_buf[switchlog_head];
    e->seq      = switchlog_seq++;
    e->from_pid = from->pid;
    e->to_pid   = to->pid;
    e->tick     = pit_get_ticks() - switchlog_start_tick;
    strncpy(e->from, from->name, sizeof(e->from) - 1);
    e->from[sizeof(e->from) - 1] = '\0';
    strncpy(e->to, to->name, sizeof(e->to) - 1);
    e->to[sizeof(e->to) - 1] = '\0';

    switchlog_head = (switchlog_head + 1) % SWITCHLOG_MAX;
    if (switchlog_count < SWITCHLOG_MAX) switchlog_count++;
}

/* Tiny Ring 3 worker machine-code loop: inc rax (48 FF C0); jmp -5 (EB FB) */
static int map_user_worker_code(uint64_t *pml4) {
    uint64_t code_phys = pmm_alloc_frame();
    if (!code_phys) return -1;
    memset((void *)code_phys, 0, PAGE_SIZE);
    uint8_t *code = (uint8_t *)code_phys;
    code[0] = 0x48;
    code[1] = 0xFF;
    code[2] = 0xC0;
    code[3] = 0xEB;
    code[4] = 0xFB;
    if (vmm_map_page(pml4, ELF_USER_LOAD_BASE, code_phys, PAGE_PRESENT | PAGE_USER) != 0) {
        pmm_free_frame(code_phys);
        return -1;
    }
    return 0;
}

void process_init(void) {
    for (size_t i = 0; i < MAX_PROCESSES; i++) {
        process_table[i].pid   = 0;
        process_table[i].state = PROC_UNUSED;
    }

    /* Initialize Kernel Idle Process (PID 0) */
    process_t *idle = &process_table[0];
    idle->pid        = 0;
    idle->ppid       = 0;
    idle->uid        = 0;
    strcpy(idle->name, "kernel_idle");
    idle->state      = PROC_RUNNING;
    idle->priority   = 1;
    idle->cpu_ticks  = 0;
    idle->time_slice = DEFAULT_QUANTUM;
    idle->ring       = 0;
    idle->pml4       = vmm_get_kernel_pml4();

    uint64_t idle_kstack = pmm_alloc_frames(4);
    idle->kernel_stack_top = idle_kstack + 4 * PAGE_SIZE;
    idle->user_stack_top   = 0;
    idle->heap_start       = 0;
    idle->heap_end         = 0;
    idle->heap_mapped_end  = 0;
    idle->cwd_inode        = 1;
    strcpy(idle->cwd_path, "/");
    fs_close_all(idle->fd_table);
    gdt_set_kernel_stack(idle->kernel_stack_top);

    current_proc = idle;

    KLOG_OK("Process Manager initialized (PID 0: kernel_idle, Max slots: %u)", MAX_PROCESSES);
}

process_t *process_get_current(void) {
    return current_proc;
}

process_t *process_create(const char *name, void (*entry_point)(void), uint32_t priority, uint32_t ring) {
    process_t *p = NULL;
    for (size_t i = 1; i < MAX_PROCESSES; i++) {
        if (process_table[i].state == PROC_UNUSED) {
            p = &process_table[i];
            break;
        }
    }

    if (!p) {
        KLOG_ERR("process_create: Process table full (exceeded %u processes)!", MAX_PROCESSES);
        return NULL;
    }

    memset(p, 0, sizeof(*p));
    p->pid        = next_pid++;
    p->ppid       = current_proc ? current_proc->pid : 0;
    p->uid        = current_proc ? current_proc->uid : 0;
    strncpy(p->name, name ? name : "process", sizeof(p->name) - 1);
    p->state      = PROC_EMBRYO;
    p->priority   = priority > 0 ? priority : 5;
    p->cpu_ticks  = 0;
    p->time_slice = DEFAULT_QUANTUM;
    p->ring       = ring;
    p->cwd_inode  = current_proc ? current_proc->cwd_inode : 1;
    strcpy(p->cwd_path, (current_proc && current_proc->cwd_path[0]) ? current_proc->cwd_path : "/");
    fs_close_all(p->fd_table);

    /* Allocate dedicated 16 KiB Kernel Stack (for Ring 0 switches and interrupts) */
    uint64_t kstack_frame = pmm_alloc_frames(4);
    if (!kstack_frame) {
        p->state = PROC_UNUSED;
        return NULL;
    }
    p->kernel_stack_top = kstack_frame + 4 * PAGE_SIZE;

    if (ring == 3) {
        p->pml4 = vmm_create_address_space();
        if (!p->pml4) {
            pmm_free_frames(kstack_frame, 4);
            p->state = PROC_UNUSED;
            return NULL;
        }

        for (uint64_t f = 0; f < USER_STACK_PAGES; f++) {
            uint64_t ustack_frame = pmm_alloc_frame();
            if (!ustack_frame) {
                vmm_destroy_address_space(p->pml4);
                pmm_free_frames(kstack_frame, 4);
                p->state = PROC_UNUSED;
                return NULL;
            }
            memset((void *)ustack_frame, 0, PAGE_SIZE);
            if (vmm_map_page(p->pml4, USER_STACK_BASE + f * PAGE_SIZE, ustack_frame,
                             PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0) {
                pmm_free_frame(ustack_frame);
                vmm_destroy_address_space(p->pml4);
                pmm_free_frames(kstack_frame, 4);
                p->state = PROC_UNUSED;
                return NULL;
            }
        }
        p->user_stack_top  = USER_STACK_TOP;
        p->heap_start      = USER_HEAP_BASE;
        p->heap_end        = USER_HEAP_BASE;
        p->heap_mapped_end = USER_HEAP_BASE;
    } else {
        p->pml4            = vmm_get_kernel_pml4();
        p->user_stack_top  = 0;
        p->heap_start      = 0;
        p->heap_end        = 0;
        p->heap_mapped_end = 0;
    }

    memset(&p->context, 0, sizeof(p->context));
    p->context.rip    = (uint64_t)entry_point;
    p->context.rsp    = (ring == 3) ? (p->user_stack_top - 16) : (p->kernel_stack_top - 16);
    p->context.cs     = (ring == 3) ? (0x20 | 3) : 0x08;
    p->context.ss     = (ring == 3) ? (0x18 | 3) : 0x10;
    p->context.rflags = 0x202;

    p->state = (entry_point != NULL) ? PROC_READY : PROC_EMBRYO;
    KLOG_OK("Process created: PID %u [\"%s\"] (Ring %u, PML4: 0x%016lx, User Stack: 0x%016lx)",
            p->pid, p->name, p->ring, (uint64_t)p->pml4, p->user_stack_top);
    return p;
}

void process_enter_user_mode(process_t *proc) {
    if (!proc) return;

    if (current_proc && current_proc != proc && current_proc->state == PROC_RUNNING) {
        current_proc->state = PROC_READY;
    }

    current_proc = proc;
    proc->state = PROC_RUNNING;

    vmm_switch_address_space(proc->pml4);
    gdt_set_kernel_stack(proc->kernel_stack_top);

    KLOG_INFO("Switching CPU privilege to Ring 3 (User Mode for PID %u: \"%s\")...",
              proc->pid, proc->name);
    enter_user_mode(proc->context.rip, proc->context.rsp, proc->context.rdi, proc->context.rsi);
}

void process_exit(interrupt_frame_t *frame, int code) {
    if (!current_proc || current_proc->pid == 0) return;

    if (code != 0) {
        KLOG_INFO("Process PID %u [\"%s\"] exited with code %d (State: TERMINATED)",
                  current_proc->pid, current_proc->name, code);
    }

    fs_close_all(current_proc->fd_table);
    current_proc->state = PROC_TERMINATED;

    /* If PID 1 exited, respawn /bin/myshell from disk in a fresh address space */
    if (current_proc->pid == 1) {
        if (code != 0) {
            KLOG_INFO("Init process terminated; reloading /bin/myshell from disk...");
        }
        process_t *sh = &process_table[1];
        strcpy(sh->name, "myshell");
        sh->state = PROC_RUNNING;
        sh->ring  = 3;
        sh->uid   = 0;
        current_proc = sh;
        gdt_set_kernel_stack(sh->kernel_stack_top);
        const char *sh_argv[] = { "/bin/myshell", NULL };
        int res = elf_load("/bin/myshell", sh, &sh->context, 1, sh_argv);
        if (res == ELF_OK) {
            vmm_switch_address_space(sh->pml4);
            enter_user_mode(sh->context.rip, sh->context.rsp, sh->context.rdi, sh->context.rsi);
        } else {
            KLOG_ERR("PANIC: Failed to reload /bin/myshell: %s", elf_error_string(res));
            while (1) { hlt(); }
        }
    }

    process_yield(frame);
}

int64_t process_sbrk(int64_t increment) {
    if (!current_proc || current_proc->ring != 3 || !current_proc->pml4 ||
        current_proc->pml4 == vmm_get_kernel_pml4()) {
        return -1;
    }

    uint64_t old_end = current_proc->heap_end;
    if (increment == 0) {
        return (int64_t)old_end;
    }

    uint64_t new_end;
    if (increment > 0) {
        if ((uint64_t)increment > USER_HEAP_MAX - old_end) {
            return -12; /* -ENOMEM */
        }
        new_end = old_end + (uint64_t)increment;
    } else {
        uint64_t dec = (uint64_t)(-increment);
        if (dec > old_end - current_proc->heap_start) {
            return -22; /* -EINVAL */
        }
        new_end = old_end - dec;
    }

    uint64_t target_mapped = PAGE_ALIGN_UP(new_end);
    if (target_mapped > current_proc->heap_mapped_end) {
        uint64_t orig_mapped = current_proc->heap_mapped_end;
        for (uint64_t v = orig_mapped; v < target_mapped; v += PAGE_SIZE) {
            uint64_t frame = pmm_alloc_frame();
            if (!frame) {
                for (uint64_t rb = orig_mapped; rb < v; rb += PAGE_SIZE) {
                    uint64_t p = vmm_virt_to_phys(current_proc->pml4, rb);
                    vmm_unmap_page(current_proc->pml4, rb);
                    if (p) pmm_free_frame(p);
                }
                return -12;
            }
            memset((void *)frame, 0, PAGE_SIZE);
            if (vmm_map_page(current_proc->pml4, v, frame,
                             PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0) {
                pmm_free_frame(frame);
                for (uint64_t rb = orig_mapped; rb < v; rb += PAGE_SIZE) {
                    uint64_t p = vmm_virt_to_phys(current_proc->pml4, rb);
                    vmm_unmap_page(current_proc->pml4, rb);
                    if (p) pmm_free_frame(p);
                }
                return -12;
            }
        }
        current_proc->heap_mapped_end = target_mapped;
    } else if (target_mapped < current_proc->heap_mapped_end) {
        for (uint64_t v = target_mapped; v < current_proc->heap_mapped_end; v += PAGE_SIZE) {
            uint64_t phys = vmm_virt_to_phys(current_proc->pml4, v);
            vmm_unmap_page(current_proc->pml4, v);
            if (phys) pmm_free_frame(phys);
        }
        current_proc->heap_mapped_end = target_mapped;
    }

    current_proc->heap_end = new_end;
    return (int64_t)old_end;
}

void scheduler_set_policy(int policy) {
    if (policy == SCHED_POLICY_RR || policy == SCHED_POLICY_PRIORITY || policy == SCHED_POLICY_FCFS) {
        current_policy = policy;
        KLOG_INFO("Scheduler policy switched: %s", scheduler_get_policy_name());
    } else {
        KLOG_WARN("scheduler_set_policy: Rejected invalid policy %d", policy);
    }
}

int scheduler_get_policy(void) {
    return current_policy;
}

void scheduler_set_quantum(uint64_t quantum) {
    if (quantum > 0 && quantum <= 100) {
        current_quantum = quantum;
        KLOG_INFO("Scheduler quantum set to %lu ticks (%lu ms)", current_quantum, current_quantum * 10);
    }
}

uint64_t scheduler_get_quantum(void) {
    return current_quantum;
}

int process_set_priority(uint32_t pid, uint32_t priority) {
    if (priority == 0 || priority > 10) return -1;
    for (size_t i = 0; i < MAX_PROCESSES; i++) {
        if (process_table[i].pid == pid && process_table[i].state != PROC_UNUSED) {
            process_table[i].priority = priority;
            return 0;
        }
    }
    return -2;
}

const char *scheduler_get_policy_name(void) {
    switch (current_policy) {
        case SCHED_POLICY_RR:       return "Round Robin (RR)";
        case SCHED_POLICY_PRIORITY: return "Priority Preemptive";
        case SCHED_POLICY_FCFS:     return "First-Come First-Served (FCFS)";
        default:                    return "Unknown";
    }
}

uint64_t scheduler_get_context_switch_count(void) {
    return stat_context_switches;
}

uint64_t scheduler_get_decision_count(void) {
    return stat_decisions;
}

uint64_t scheduler_get_ticks_remaining(void) {
    return current_proc ? current_proc->time_slice : 0;
}

void scheduler_switchlog_set(bool enable) {
    if (enable) {
        switchlog_head       = 0;
        switchlog_count      = 0;
        switchlog_seq        = 0;
        switchlog_start_tick = pit_get_ticks();
        switchlog_enabled    = true;
    } else {
        switchlog_enabled = false;
    }
}

bool scheduler_switchlog_active(void) {
    return switchlog_enabled;
}

uint32_t scheduler_switchlog_count(void) {
    return switchlog_count;
}

bool scheduler_switchlog_get(uint32_t idx, user_switch_entry_t *out) {
    if (!out || idx >= switchlog_count) return false;
    uint32_t oldest = (switchlog_head + SWITCHLOG_MAX - switchlog_count) % SWITCHLOG_MAX;
    *out = switchlog_buf[(oldest + idx) % SWITCHLOG_MAX];
    return true;
}

static process_t *scheduler_pick_next(void) {
    stat_decisions++;

    if (current_policy == SCHED_POLICY_PRIORITY) {
        process_t *best = NULL;
        for (size_t i = 1; i < MAX_PROCESSES; i++) {
            if (process_table[i].state == PROC_READY || process_table[i].state == PROC_RUNNING) {
                if (!best || process_table[i].priority > best->priority) {
                    best = &process_table[i];
                }
            }
        }
        return best ? best : &process_table[0];
    }

    if (current_policy == SCHED_POLICY_FCFS) {
        if (current_proc && current_proc->state == PROC_RUNNING && current_proc->pid != 0) {
            return current_proc;
        }
        for (size_t i = 1; i < MAX_PROCESSES; i++) {
            if (process_table[i].state == PROC_READY) {
                return &process_table[i];
            }
        }
        return &process_table[0];
    }

    size_t current_idx = current_proc ? (size_t)(current_proc - process_table) : 0;
    for (size_t offset = 1; offset < MAX_PROCESSES; offset++) {
        size_t candidate = (current_idx + offset) % MAX_PROCESSES;
        if (candidate == 0) continue;
        if (process_table[candidate].state == PROC_READY || process_table[candidate].state == PROC_RUNNING) {
            return &process_table[candidate];
        }
    }

    return (current_proc && current_proc->state == PROC_RUNNING) ? current_proc : &process_table[0];
}

void scheduler_tick(interrupt_frame_t *frame) {
    if (!current_proc) return;

    current_proc->cpu_ticks++;

    if (current_policy != SCHED_POLICY_FCFS) {
        if (current_proc->time_slice > 0) {
            current_proc->time_slice--;
        }
    }

    if (current_policy == SCHED_POLICY_FCFS) {
        return;
    }

    if (current_proc->time_slice == 0) {
        current_proc->time_slice = current_quantum;

        process_t *next_proc = scheduler_pick_next();
        if (next_proc && next_proc != current_proc) {
            stat_context_switches++;
            record_context_switch(current_proc, next_proc);

            current_proc->context = *frame;
            if (current_proc->state == PROC_RUNNING) {
                current_proc->state = PROC_READY;
            }

            current_proc = next_proc;
            current_proc->state = PROC_RUNNING;
            vmm_switch_address_space(current_proc->pml4);
            gdt_set_kernel_stack(current_proc->kernel_stack_top);

            *frame = current_proc->context;
        }
    }
}

void process_yield(interrupt_frame_t *frame) {
    process_t *next_proc = scheduler_pick_next();
    if (next_proc) {
        if (next_proc != current_proc || current_proc->state == PROC_TERMINATED) {
            stat_context_switches++;
            record_context_switch(current_proc, next_proc);
            if (frame && current_proc->state == PROC_RUNNING) {
                current_proc->context = *frame;
                current_proc->state = PROC_READY;
            }
            current_proc = next_proc;
            current_proc->state = PROC_RUNNING;
            vmm_switch_address_space(current_proc->pml4);
            gdt_set_kernel_stack(current_proc->kernel_stack_top);
            if (frame) {
                *frame = current_proc->context;
            }
        }
    }
}

int process_spawn_worker(const char *name, uint32_t priority) {
    if (!name || name[0] == '\0') {
        name = "worker";
    }
    if (priority == 0) priority = 5;
    if (priority > 10) priority = 10;

    /* 1. Check if 'name' refers to an executable ELF file stored on MiniFS disk */
    char candidate[128];
    const char *search_prefixes[] = { "", "/bin/", "/" };
    fs_stat_t st;
    bool found = false;

    for (size_t i = 0; i < 3; i++) {
        if (search_prefixes[i][0] == '\0') {
            strncpy(candidate, name, sizeof(candidate) - 1);
        } else {
            if (name[0] == '/') continue;
            candidate[0] = '\0';
            strncat(candidate, search_prefixes[i], sizeof(candidate) - 1);
            strncat(candidate, name, sizeof(candidate) - strlen(candidate) - 1);
        }
        candidate[sizeof(candidate) - 1] = '\0';

        if (fs_stat(candidate, &st) == 0 && st.type == FS_TYPE_FILE) {
            found = true;
            break;
        }
    }

    if (found) {
        const char *bname = candidate;
        for (const char *p = candidate; *p; p++) {
            if (*p == '/') bname = p + 1;
        }

        process_t *p = process_create(bname, NULL, priority, 3);
        if (!p) {
            return -1;
        }

        int res = elf_load(candidate, p, &p->context, 0, NULL);
        if (res != ELF_OK) {
            KLOG_ERR("process_spawn: ELF load of \"%s\" failed: %s",
                     candidate, elf_error_string(res));
            uint64_t kstack_frame = p->kernel_stack_top - 4 * PAGE_SIZE;
            vmm_destroy_address_space(p->pml4);
            pmm_free_frames(kstack_frame, 4);
            p->state = PROC_UNUSED;
            return -2;
        }

        p->state = PROC_READY;
        return (int)p->pid;
    }

    /* 2. Fallback: Isolated unprivileged Ring 3 background worker in its own PML4 */
    process_t *p = process_create(name, NULL, priority, 3);
    if (!p) {
        return -1;
    }
    p->uid = 1000; /* Unprivileged worker */
    if (map_user_worker_code(p->pml4) != 0) {
        uint64_t kstack_frame = p->kernel_stack_top - 4 * PAGE_SIZE;
        vmm_destroy_address_space(p->pml4);
        pmm_free_frames(kstack_frame, 4);
        p->state = PROC_UNUSED;
        return -1;
    }
    p->context.rip = ELF_USER_LOAD_BASE;
    p->state = PROC_READY;
    return (int)p->pid;
}

int process_kill(uint32_t pid) {
    if (pid == 0 || pid == 1) {
        return -1;
    }

    for (size_t i = 2; i < MAX_PROCESSES; i++) {
        if (process_table[i].pid == pid && process_table[i].state != PROC_UNUSED) {
            if (process_table[i].state == PROC_TERMINATED) {
                return -2;
            }
            fs_close_all(process_table[i].fd_table);
            process_table[i].state = PROC_TERMINATED;
            KLOG_INFO("Process PID %u [\"%s\"] terminated via kill request",
                      pid, process_table[i].name);
            return 0;
        }
    }
    return -3;
}

int process_reap(uint32_t pid) {
    if (pid == 0 || pid == 1) {
        return -1;
    }

    for (size_t i = 2; i < MAX_PROCESSES; i++) {
        if (process_table[i].pid == pid && process_table[i].state != PROC_UNUSED) {
            if (process_table[i].state != PROC_TERMINATED) {
                return -2;
            }

            if (process_table[i].kernel_stack_top) {
                uint64_t kstack_frame = process_table[i].kernel_stack_top - 4 * PAGE_SIZE;
                pmm_free_frames(kstack_frame, 4);
            }

            if (process_table[i].pml4 && process_table[i].pml4 != vmm_get_kernel_pml4()) {
                vmm_destroy_address_space(process_table[i].pml4);
            }

            fs_close_all(process_table[i].fd_table);

            KLOG_INFO("Process PID %u [\"%s\"] reaped (PCB slot and all user/ELF frames reclaimed)",
                      pid, process_table[i].name);

            memset(&process_table[i], 0, sizeof(process_table[i]));
            process_table[i].state = PROC_UNUSED;
            return 0;
        }
    }

    return -3;
}

int process_fork(interrupt_frame_t *parent_frame, const char *target) {
    if (!current_proc || !parent_frame) return -1;

    process_t *src = NULL;
    if (!target || target[0] == '\0' || strcmp(target, "self") == 0 || strcmp(target, "shell") == 0) {
        src = current_proc;
    } else {
        bool is_num = true;
        for (const char *s = target; *s; s++) {
            if (*s < '0' || *s > '9') {
                is_num = false;
                break;
            }
        }

        if (is_num) {
            uint32_t t_pid = 0;
            for (const char *s = target; *s >= '0' && *s <= '9'; s++) {
                t_pid = t_pid * 10 + (*s - '0');
            }
            for (size_t i = 1; i < MAX_PROCESSES; i++) {
                if (process_table[i].pid == t_pid && process_table[i].state != PROC_UNUSED) {
                    src = &process_table[i];
                    break;
                }
            }
        } else {
            for (size_t i = 1; i < MAX_PROCESSES; i++) {
                if (process_table[i].state != PROC_UNUSED && strcmp(process_table[i].name, target) == 0) {
                    src = &process_table[i];
                    break;
                }
            }
        }

        if (!src) return -2;
        if (src->state == PROC_TERMINATED) return -3;
    }

    process_t *child = NULL;
    for (size_t i = 1; i < MAX_PROCESSES; i++) {
        if (process_table[i].state == PROC_UNUSED) {
            child = &process_table[i];
            break;
        }
    }
    if (!child) {
        KLOG_ERR("fork: Process table full (exceeded %u processes)!", MAX_PROCESSES);
        return -1;
    }

    memset(child, 0, sizeof(*child));
    child->pid        = next_pid++;
    child->ppid       = src->pid;
    child->uid        = src->uid;
    strncpy(child->name, src->name, sizeof(child->name) - 1);
    child->state      = PROC_EMBRYO;
    child->priority   = src->priority;
    child->cpu_ticks  = 0;
    child->time_slice = DEFAULT_QUANTUM;
    child->ring       = src->ring;
    child->cwd_inode  = src->cwd_inode;
    strncpy(child->cwd_path, src->cwd_path, sizeof(child->cwd_path) - 1);
    memcpy(child->fd_table, src->fd_table, sizeof(child->fd_table));

    uint64_t kstack_frame = pmm_alloc_frames(4);
    if (!kstack_frame) {
        child->state = PROC_UNUSED;
        return -1;
    }
    child->kernel_stack_top = kstack_frame + 4 * PAGE_SIZE;

    if (src->ring == 3) {
        /* Clone entire user address space (code, data, bss, user heap, user stack) */
        child->pml4 = vmm_clone_address_space(src->pml4);
        if (!child->pml4) {
            pmm_free_frames(kstack_frame, 4);
            child->state = PROC_UNUSED;
            return -1;
        }
        child->user_stack_top  = src->user_stack_top;
        child->heap_start      = src->heap_start;
        child->heap_end        = src->heap_end;
        child->heap_mapped_end = src->heap_mapped_end;
        child->context         = (src == current_proc) ? *parent_frame : src->context;
        child->context.rax     = 0;
    } else {
        child->pml4           = vmm_get_kernel_pml4();
        child->user_stack_top = 0;
        child->context        = (src == current_proc) ? *parent_frame : src->context;
        int64_t stack_delta   = (int64_t)child->kernel_stack_top - (int64_t)src->kernel_stack_top;
        child->context.rsp    = ((src == current_proc) ? parent_frame->rsp : src->context.rsp) + stack_delta;
        child->context.rbp    = ((src == current_proc) ? parent_frame->rbp : src->context.rbp) + stack_delta;
        child->context.rax    = 0;
    }

    child->state = PROC_READY;

    KLOG_OK("Process forked: Source PID %u [\"%s\"] -> Clone PID %u [\"%s\"] (Isolated PML4: 0x%016lx)",
            src->pid, src->name, child->pid, child->name, (uint64_t)child->pml4);

    return (int)child->pid;
}

int process_exec(interrupt_frame_t *frame, const char *prog_name) {
    if (!current_proc || !frame) return -1;
    if (!prog_name || prog_name[0] == '\0') return -2;

    char kcmd[256];
    strncpy(kcmd, prog_name, sizeof(kcmd) - 1);
    kcmd[sizeof(kcmd) - 1] = '\0';

    char *argv[32];
    int argc = 0;
    char *p = kcmd;

    while (*p && argc < 31) {
        while (*p == ' ') p++;
        if (*p == '\0') break;

        if (*p == '"' || *p == '\'') {
            char quote = *p++;
            argv[argc++] = p;
            while (*p && *p != quote) p++;
            if (*p == quote) *p++ = '\0';
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ') p++;
            if (*p) *p++ = '\0';
        }
    }
    argv[argc] = NULL;

    if (argc == 0) return -2;

    const char *prog = argv[0];

    if (strcmp(prog, "z1") == 0 || strcmp(prog, "worker") == 0) {
        uint64_t *new_pml4 = vmm_create_address_space();
        if (!new_pml4) return -12;
        if (map_user_worker_code(new_pml4) != 0) {
            vmm_destroy_address_space(new_pml4);
            return -12;
        }
        for (uint64_t f = 0; f < USER_STACK_PAGES; f++) {
            uint64_t st = pmm_alloc_frame();
            if (!st || vmm_map_page(new_pml4, USER_STACK_BASE + f * PAGE_SIZE, st,
                                    PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0) {
                if (st) pmm_free_frame(st);
                vmm_destroy_address_space(new_pml4);
                return -12;
            }
            memset((void *)st, 0, PAGE_SIZE);
        }
        uint64_t *old_pml4 = current_proc->pml4;
        current_proc->pml4 = new_pml4;
        current_proc->user_stack_top = USER_STACK_TOP;
        current_proc->heap_start = current_proc->heap_end = current_proc->heap_mapped_end = USER_HEAP_BASE;
        vmm_switch_address_space(new_pml4);
        if (old_pml4 && old_pml4 != vmm_get_kernel_pml4()) {
            vmm_destroy_address_space(old_pml4);
        }
        strncpy(current_proc->name, prog, sizeof(current_proc->name) - 1);
        current_proc->name[sizeof(current_proc->name) - 1] = '\0';
        frame->rsp = USER_STACK_TOP - 16;
        frame->rbp = frame->rsp;
        frame->rip = ELF_USER_LOAD_BASE;
        frame->rax = 0; frame->rbx = 0; frame->rcx = 0; frame->rdx = 0;
        frame->rsi = 0; frame->rdi = 0;
        frame->r8  = 0; frame->r9  = 0; frame->r10 = 0; frame->r11 = 0;
        frame->r12 = 0; frame->r13 = 0; frame->r14 = 0; frame->r15 = 0;
        frame->cs  = (0x20 | 3);
        frame->ss  = (0x18 | 3);
        frame->rflags = 0x202;
        return 0;
    }

    char candidate[128];
    const char *search_prefixes[] = { "", "/bin/", "/" };
    fs_stat_t st;
    bool found = false;

    for (size_t i = 0; i < 3; i++) {
        if (search_prefixes[i][0] == '\0') {
            strncpy(candidate, prog, sizeof(candidate) - 1);
        } else {
            if (prog[0] == '/') continue;
            candidate[0] = '\0';
            strncat(candidate, search_prefixes[i], sizeof(candidate) - 1);
            strncat(candidate, prog, sizeof(candidate) - strlen(candidate) - 1);
        }
        candidate[sizeof(candidate) - 1] = '\0';

        if (fs_stat(candidate, &st) == 0 && st.type == FS_TYPE_FILE) {
            found = true;
            break;
        }
    }

    if (!found) {
        KLOG_ERR("process_exec: Executable \"%s\" not found on MiniFS disk", prog);
        return -2;
    }

    int res = elf_load(candidate, current_proc, frame, argc, (const char *const *)argv);
    if (res == ELF_OK) {
        return 0;
    }

    KLOG_ERR("process_exec: ELF load of \"%s\" failed: %s", candidate, elf_error_string(res));
    return res;
}

size_t process_get_list(user_proc_info_t *list, size_t max_count) {
    if (!list || max_count == 0) return 0;

    size_t count = 0;
    for (size_t i = 0; i < MAX_PROCESSES && count < max_count; i++) {
        if (process_table[i].state != PROC_UNUSED) {
            list[count].pid       = process_table[i].pid;
            list[count].ppid      = process_table[i].ppid;
            strncpy(list[count].name, process_table[i].name, sizeof(list[count].name) - 1);
            list[count].name[sizeof(list[count].name) - 1] = '\0';
            list[count].state     = (uint32_t)process_table[i].state;
            list[count].priority  = process_table[i].priority;
            list[count].cpu_ticks = process_table[i].cpu_ticks;
            list[count].ring      = process_table[i].ring;
            count++;
        }
    }
    return count;
}
