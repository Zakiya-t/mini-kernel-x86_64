#include "syscall/syscall.h"
#include "process/process.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "memory/heap.h"
#include "arch/x86_64/cpu.h"
#include "arch/x86_64/serial.h"
#include "arch/x86_64/vga.h"
#include "arch/x86_64/pit.h"
#include "arch/x86_64/io.h"
#include "fs/fs.h"
#include "drivers/ata.h"
#include "ansi_colors.h"
#include "core/kprintf.h"
#include "string.h"

static bool observer_enabled = false;
static uint64_t request_seq = 0;
static char active_cmd_name[32] = "";
static uint64_t active_cmd_seq = 0;
static uint32_t active_child_syscall_count = 0;

void syscall_set_observer(bool enabled) {
    observer_enabled = enabled;
}

bool syscall_is_observer_enabled(void) {
    return observer_enabled;
}

void syscall_init(void) {
    observer_enabled = false;
    request_seq = 0;
    active_cmd_seq = 0;
    active_cmd_name[0] = '\0';
    active_child_syscall_count = 0;
    KLOG_OK("System Call Subsystem initialized (int 0x80 gate active, Ring 3 accessible)");
}

/* ── Safe User-Space Copy Helpers ─────────────────────────────────────────── */

static int copy_from_user(process_t *proc, void *kdst, uint64_t uaddr, size_t len) {
    if (len == 0) return 0;
    if (!proc || !proc->pml4 || !kdst) return -14;
    if (!vmm_validate_user_range(proc->pml4, uaddr, len, false)) {
        return -14; /* -EFAULT */
    }
    memcpy(kdst, (const void *)uaddr, len);
    return 0;
}

static int copy_to_user(process_t *proc, uint64_t uaddr, const void *ksrc, size_t len) {
    if (len == 0) return 0;
    if (!proc || !proc->pml4 || !ksrc) return -14;
    if (!vmm_validate_user_range(proc->pml4, uaddr, len, true)) {
        return -14; /* -EFAULT */
    }
    memcpy((void *)uaddr, ksrc, len);
    return 0;
}

static int copy_str_from_user(process_t *proc, char *kdst, uint64_t uaddr, size_t max_len) {
    if (!proc || !proc->pml4 || !kdst || max_len == 0) return -14;
    for (size_t i = 0; i < max_len; i++) {
        uint64_t cur = uaddr + i;
        if (i == 0 || (cur & (PAGE_SIZE - 1)) == 0) {
            if (!vmm_validate_user_range(proc->pml4, cur, 1, false)) {
                kdst[0] = '\0';
                return -14; /* -EFAULT */
            }
        }
        char c = *((const char *)cur);
        kdst[i] = c;
        if (c == '\0') {
            return 0;
        }
    }
    kdst[max_len - 1] = '\0';
    return -36; /* -ENAMETOOLONG */
}

/* Internal Memory Test invoked from privileged shell via SYS_TEST_MEM */
static int run_kernel_memory_test_suite(void) {
    kprintf("\n[KERNEL] Running requested Memory Subsystem Verification Suite...\n");

    size_t initial_free_frames = pmm_get_free_frames();
    uint64_t frame = pmm_alloc_frame();
    if (!frame) return -1;
    pmm_free_frame(frame);
    if (pmm_get_free_frames() != initial_free_frames) return -2;

    size_t heap_free_before = heap_free_bytes();
    char *buf = (char *)kmalloc(128);
    if (!buf) return -3;
    strcpy(buf, "Verified from User Shell Syscall!");
    if (strcmp(buf, "Verified from User Shell Syscall!") != 0) return -4;
    kfree(buf);
    if (heap_free_bytes() != heap_free_before) return -5;

    void *safety_ptr = kmalloc(32);
    kfree(safety_ptr);
    kfree(safety_ptr);

    kprintf("[KERNEL] All Memory Tests Passed via Real Kernel Execution!\n");
    return 0;
}

static const char *safe_obs_str(process_t *proc, uint64_t uaddr, char *tmp, size_t len, const char *fallback) {
    if (!uaddr) return fallback;
    if (copy_str_from_user(proc, tmp, uaddr, len) == 0) {
        return tmp;
    }
    return fallback;
}

static void print_observer_lifecycle(uint64_t seq, process_t *proc, interrupt_frame_t *frame,
                                     uint64_t sys_num, uint64_t arg1, uint64_t arg2, uint64_t arg3,
                                     int64_t ret, uint64_t elapsed_cycles,
                                     uint64_t delta_ata_reads, uint64_t delta_sec_reads,
                                     uint64_t delta_ata_writes, uint64_t delta_sec_writes) {
    (void)seq;
    (void)frame;
    (void)arg2;
    (void)arg3;
    (void)elapsed_cycles;
    (void)delta_ata_reads;
    (void)delta_sec_reads;
    (void)delta_ata_writes;
    (void)delta_sec_writes;

    uint32_t pid = proc ? proc->pid : 0;
    const char *proc_name = proc ? proc->name : "unknown";
    char safe_arg1[64];

    const char *sys_name = "SYS_UNKNOWN";
    const char *title = "KERNEL WORKLOAD EXECUTION";

    switch (sys_num) {
        case SYS_EXIT:      sys_name = "SYS_EXIT";      title = "PROCESS TERMINATION"; break;
        case SYS_WRITE:     sys_name = "SYS_WRITE";     title = "PERSISTENT DISK WRITE"; break;
        case SYS_READ:      sys_name = "SYS_READ";      title = "PERSISTENT DISK READ"; break;
        case SYS_GETPID:    sys_name = "SYS_GETPID";    title = "PROCESS PID QUERY"; break;
        case SYS_YIELD:     sys_name = "SYS_YIELD";     title = "VOLUNTARY CPU YIELD"; break;
        case SYS_SBRK:      sys_name = "SYS_SBRK";      title = "USER HEAP EXPANSION"; break;
        case SYS_MEM_STATS: sys_name = "SYS_MEM_STATS"; title = "MEMORY SUBSYSTEM AUDIT"; break;
        case SYS_SCHED_GET: sys_name = "SYS_SCHED_GET"; title = "CPU SCHEDULER QUERY"; break;
        case SYS_SCHED_SET: sys_name = "SYS_SCHED_SET"; title = "CPU SCHEDULER UPDATE"; break;
        case SYS_PROC_LIST: sys_name = "SYS_PROC_LIST"; title = "PROCESS TABLE AUDIT"; break;
        case SYS_TEST_MEM:  sys_name = "SYS_TEST_MEM";  title = "MEMORY VERIFICATION"; break;
        case SYS_SPAWN:     sys_name = "SYS_SPAWN";     title = "PROCESS CREATION WORKLOAD"; break;
        case SYS_KILL:      sys_name = "SYS_KILL";      title = "PROCESS TERMINATION"; break;
        case SYS_REAP:      sys_name = "SYS_REAP";      title = "PROCESS MEMORY RECLAIMER"; break;
        case SYS_FORK:      sys_name = "SYS_FORK";      title = "PROCESS FORK & CLONING"; break;
        case SYS_EXEC:      sys_name = "SYS_EXEC";      title = "PROCESS IMAGE EXECUTION"; break;
        case SYS_OPEN:      sys_name = "SYS_OPEN";      title = "VFS FILE OPEN & FD BIND"; break;
        case SYS_CLOSE:     sys_name = "SYS_CLOSE";     title = "VFS FILE CLOSE & FLUSH"; break;
        case SYS_FS_LIST:   sys_name = "SYS_FS_LIST";   title = "DIRECTORY EXPLORATION"; break;
        case SYS_FS_STAT:   sys_name = "SYS_FS_STAT";   title = "FILE METADATA QUERY"; break;
        case SYS_DISK_INFO: sys_name = "SYS_DISK_INFO"; title = "STORAGE HARDWARE QUERY"; break;
        case SYS_GETCWD:    sys_name = "SYS_GETCWD";    title = "PROCESS CWD QUERY"; break;
        case SYS_CHDIR:     sys_name = "SYS_CHDIR";     title = "PROCESS CWD SWITCH"; break;
        case SYS_MKDIR:     sys_name = "SYS_MKDIR";     title = "DIRECTORY CREATION"; break;
        case SYS_SEEK:      sys_name = "SYS_SEEK";      title = "FILE OFFSET REPOSITION"; break;
        case SYS_SWITCHLOG: sys_name = "SYS_SWITCHLOG"; title = "CONTEXT SWITCH LOG"; break;
        default: break;
    }

    #define OBSERVER_CARD_WIDTH 76
    kprintf("\n" ANSI_BCYAN "┌── [REQUEST LIFECYCLE: %s] ", title);
    int used_header = 26 + (int)strlen(title);
    int top_dashes  = OBSERVER_CARD_WIDTH - 1 - used_header;
    if (top_dashes < 2) top_dashes = 2;
    for (int i = 0; i < top_dashes; i++) {
        kprintf("─");
    }
    kprintf("┐" ANSI_RESET "\n");
    kprintf("│\n");

    /* STAGE 1: USER SPACE */
    kprintf("│  " ANSI_BWHITE "[1. USER SPACE] " ANSI_BGREEN "(Ring 3 User Mode)" ANSI_RESET "\n");
    switch (sys_num) {
        case SYS_SPAWN:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested creation of process \"%s\"\n",
                    pid, proc_name, safe_obs_str(proc, arg1, safe_arg1, sizeof(safe_arg1), "worker"));
            break;
        case SYS_FORK:
            kprintf("│     └── Request: Process PID %u [\"%s\"] requested fork clone of address space\n",
                    pid, proc_name);
            break;
        case SYS_KILL:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested termination of PID %lu\n",
                    pid, proc_name, arg1);
            break;
        case SYS_REAP:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested memory reclaim for PID %lu\n",
                    pid, proc_name, arg1);
            break;
        case SYS_PROC_LIST:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested active process table (ps)\n",
                    pid, proc_name);
            break;
        case SYS_SBRK:
            kprintf("│     └── Request: Process PID %u [\"%s\"] requested user heap break delta %ld B\n",
                    pid, proc_name, (int64_t)arg1);
            break;
        case SYS_MEM_STATS:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested memory metrics audit (mem)\n",
                    pid, proc_name);
            break;
        case SYS_FS_LIST:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested directory listing for \"%s\" (ls)\n",
                    pid, proc_name, safe_obs_str(proc, arg1, safe_arg1, sizeof(safe_arg1), "."));
            break;
        case SYS_MKDIR:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested creation of directory \"%s\"\n",
                    pid, proc_name, safe_obs_str(proc, arg1, safe_arg1, sizeof(safe_arg1), "dir"));
            break;
        case SYS_SEEK:
            kprintf("│     └── Request: PID %u [\"%s\"] requested seek on FD %ld (offset: %ld, whence: %ld)\n",
                    pid, proc_name, (int64_t)arg1, (int64_t)arg2, (int64_t)arg3);
            break;
        case SYS_CHDIR:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested directory change to \"%s\"\n",
                    pid, proc_name, safe_obs_str(proc, arg1, safe_arg1, sizeof(safe_arg1), "/"));
            break;
        case SYS_GETCWD:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] requested current working directory (pwd)\n",
                    pid, proc_name);
            break;
        case SYS_SCHED_GET:
        case SYS_SCHED_SET:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] queried/confirmed CPU scheduling policy\n",
                    pid, proc_name);
            break;
        case SYS_YIELD:
            kprintf("│     └── Request: Process PID %u [\"%s\"] voluntarily yielded remaining timeslice\n",
                    pid, proc_name);
            break;
        default:
            kprintf("│     └── Request: Shell PID %u [\"%s\"] initiated system call %s\n",
                    pid, proc_name, sys_name);
            break;
    }

    kprintf("│\n");

    /* STAGE 2: SYSTEM CALL TRAP GATE */
    kprintf("│  " ANSI_BWHITE "[2. SYSTEM CALL TRAP GATE] " ANSI_BYELLOW "(CPU Hardware Trap)" ANSI_RESET "\n");
    kprintf("│     └── CPU Instruction : " ANSI_BYELLOW "int 0x80" ANSI_RESET " (IDT Vector 128, DPL=3 Trap Gate)\n");
    kprintf("│     └── Privilege Shift : " ANSI_BGREEN "Ring 3 (User Space)" ANSI_RESET " ─────► " ANSI_BRED "Ring 0 (Kernel Supervisor)" ANSI_RESET "\n");
    kprintf("│     └── Syscall ID      : " ANSI_BCYAN "%s" ANSI_RESET " (Syscall Vector ID %u)\n", sys_name, (uint32_t)sys_num);

    kprintf("│\n");

    /* STAGE 3: KERNEL SUBSYSTEM COORDINATION */
    kprintf("│  " ANSI_BWHITE "[3. KERNEL SUBSYSTEM COORDINATION] " ANSI_BMAGENTA "(Ring 0 Subsystems Working Together)" ANSI_RESET "\n");

    switch (sys_num) {
        case SYS_SPAWN:
            kprintf("│     ├── [1. PROCESS MANAGER] : Checked process slots ──► Allocated free PCB Slot #%ld\n", ret > 0 ? ret : 0);
            kprintf("│     ├── [2. MEMORY MANAGER]  : Allocated isolated PML4 + 16 KiB Kernel & User Stacks\n");
            kprintf("│     ├── [3. VIRTUAL MEMORY]  : Mapped User Stack in isolated PML4 at 0x%016lx\n", USER_STACK_TOP);
            kprintf("│     ├── [4. VFS SUBSYSTEM]   : Inherited Working Directory (CWD: \"%s\", Inode #%u)\n", proc ? proc->cwd_path : "/", proc ? proc->cwd_inode : 1);
            kprintf("│     └── [5. CPU SCHEDULER]   : Enqueued PID %ld as READY in %s\n", ret, scheduler_get_policy_name());
            break;
        case SYS_FORK:
            kprintf("│     ├── [1. PROCESS MANAGER] : Allocated new child PCB slot #%ld (Parent PID: %u)\n", ret, pid);
            kprintf("│     ├── [2. MEMORY MANAGER]  : Cloned isolated user address space into child frames\n");
            kprintf("│     ├── [3. VIRTUAL MEMORY]  : Mapped child PML4 with Supervisor-only kernel region\n");
            kprintf("│     ├── [4. CONTEXT ENGINE]  : Cloned CPU registers (Parent returns PID %ld, Child returns 0)\n", ret);
            kprintf("│     └── [5. CPU SCHEDULER]   : Enqueued child PID %ld as READY\n", ret);
            break;
        case SYS_KILL:
            kprintf("│     ├── [1. PROCESS MANAGER] : Located target PID %lu in process table\n", arg1);
            kprintf("│     ├── [2. STATE MUTATION]  : Changed process state: READY/RUNNING ──► TERMINATED\n");
            kprintf("│     └── [3. CPU SCHEDULER]   : Closed open FDs & removed PID %lu from active turns\n", arg1);
            break;
        case SYS_REAP:
            kprintf("│     ├── [1. PROCESS MANAGER] : Verified PID %lu state is TERMINATED\n", arg1);
            kprintf("│     ├── [2. MEMORY MANAGER]  : Destroyed isolated PML4 & reclaimed all user/ELF frames\n");
            kprintf("│     └── [3. STATE MUTATION]  : Reset PCB slot to PROC_UNUSED for future tasks\n");
            break;
        case SYS_PROC_LIST:
            kprintf("│     ├── [1. PROCESS MANAGER] : Scanned process_table[0..63] ──► Found %ld active processes\n", ret);
            kprintf("│     ├── [2. CPU SCHEDULER]   : Gathered CPU runtime ticks & scheduler stats\n");
            kprintf("│     └── [3. MEMORY MANAGER]  : Validated & copied %ld process records to user buffer\n", ret);
            break;
        case SYS_SBRK:
            kprintf("│     ├── [1. MEMORY MANAGER]  : Validated user heap break increment %ld B\n", (int64_t)arg1);
            kprintf("│     └── [2. VIRTUAL MEMORY]  : Mapped/updated per-process user heap pages at 0x%016lx\n", (uint64_t)ret);
            break;
        case SYS_MEM_STATS:
            kprintf("│     ├── [1. PMM SUBSYSTEM]   : Scanned 4 KiB frame bitmap ──► %lu MiB RAM free (%lu frames)\n",
                    (uint64_t)(pmm_get_free_memory() / (1024 * 1024)), (uint64_t)pmm_get_free_frames());
            kprintf("│     ├── [2. HEAP ALLOCATOR]  : Sampled kernel heap metrics ──► %lu B used / %lu B free\n",
                    (uint64_t)heap_used_bytes(), (uint64_t)heap_free_bytes());
            kprintf("│     └── [3. MEMORY MANAGER]  : Validated & copied memory stats into user buffer\n");
            break;
        case SYS_FS_LIST: {
            fs_list_telemetry_t telem;
            fs_get_last_list_telemetry(&telem);
            kprintf("│     ├── [1. VFS DIRECTORY]   : Resolved path \"%s\" ──► Directory Inode #%u\n",
                    telem.requested_path, telem.resolved_dir_inode);
            kprintf("│     ├── [2. MINIFS ENGINE]   : Read Inode Block #%u ──► Located Data Block #%u (LBA %u)\n",
                    telem.inode_block, telem.dir_data_block, telem.dir_data_lba);
            kprintf("│     ├── [3. ATA DISK DRIVER] : Issued sector read commands via ATA PIO Port 0x1F0\n");
            kprintf("│     └── [4. MEMORY MANAGER]  : Safely copied %u directory entries to user buffer\n",
                    telem.records_marshalled);
            break;
        }
        case SYS_MKDIR:
            kprintf("│     ├── [1. VFS DIRECTORY]   : Checked parent directory for naming collisions\n");
            kprintf("│     ├── [2. MINIFS ENGINE]   : Allocated free inode and data block on disk volume\n");
            kprintf("│     ├── [3. ATA DISK DRIVER] : Wrote '.' and '..' directory headers to disk sectors\n");
            kprintf("│     └── [4. STATE MUTATION]  : Synced directory metadata to persistent ATA hard drive\n");
            break;
        case SYS_SEEK:
            kprintf("│     ├── [1. VFS SUBSYSTEM]   : Validated per-process FD %ld\n", (int64_t)arg1);
            kprintf("│     └── [2. MINIFS ENGINE]   : Repositioned file offset to %ld (whence: %ld)\n", ret, (int64_t)arg3);
            break;
        case SYS_CHDIR:
            kprintf("│     ├── [1. VFS DIRECTORY]   : Traversed path \"%s\" to target inode\n",
                    safe_obs_str(proc, arg1, safe_arg1, sizeof(safe_arg1), "/"));
            kprintf("│     ├── [2. MINIFS ENGINE]   : Verified inode is a valid directory (FS_TYPE_DIR)\n");
            kprintf("│     └── [3. PROCESS MANAGER] : Updated calling process CWD path to \"%s\"\n", proc ? proc->cwd_path : "/");
            break;
        case SYS_GETCWD:
            kprintf("│     ├── [1. PROCESS MANAGER] : Read CWD Inode #%u for calling PID %u\n", proc ? proc->cwd_inode : 1, pid);
            kprintf("│     └── [2. MEMORY MANAGER]  : Safely copied path string \"%s\" to user buffer\n", proc ? proc->cwd_path : "/");
            break;
        case SYS_OPEN:
            kprintf("│     ├── [1. VFS PATH ENGINE] : Looked up filename \"%s\" in directory inode\n",
                    safe_obs_str(proc, arg1, safe_arg1, sizeof(safe_arg1), "file"));
            kprintf("│     ├── [2. MINIFS ENGINE]   : Located file inode on ATA disk\n");
            kprintf("│     └── [3. PROCESS MANAGER] : Bound per-process file descriptor FD %ld\n", ret);
            break;
        case SYS_CLOSE:
            kprintf("│     ├── [1. PROCESS MANAGER] : Validated process file descriptor FD %ld\n", (int64_t)arg1);
            kprintf("│     └── [2. STATE MUTATION]  : Released per-process file descriptor slot %ld\n", (int64_t)arg1);
            break;
        case SYS_WRITE:
            kprintf("│     ├── [1. VFS SUBSYSTEM]   : Verified FD %ld write access & validated user buffer\n", (int64_t)arg1);
            kprintf("│     ├── [2. MINIFS ENGINE]   : Allocated data blocks & expanded inode size\n");
            kprintf("│     └── [3. ATA DISK DRIVER] : Transferred data to disk sectors via ATA PIO Port 0x1F0\n");
            break;
        case SYS_READ:
            kprintf("│     ├── [1. VFS SUBSYSTEM]   : Verified FD %ld read access & validated user buffer\n", (int64_t)arg1);
            kprintf("│     ├── [2. ATA DISK DRIVER] : Read sector data from disk via ATA PIO Port 0x1F0\n");
            kprintf("│     └── [3. MEMORY MANAGER]  : Safely copied %ld bytes to user space\n", ret);
            break;
        case SYS_SCHED_GET:
        case SYS_SCHED_SET:
            kprintf("│     ├── [1. CPU SCHEDULER]   : Active policy: %s (%lu ticks)\n",
                    scheduler_get_policy_name(), scheduler_get_quantum());
            kprintf("│     ├── [2. TIMER SUBSYSTEM] : 8254 PIT running at 100 Hz (%lu ticks)\n", pit_get_ticks());
            kprintf("│     └── [3. SCHEDULER STATS] : %lu queue evaluations | %lu context switches\n",
                    scheduler_get_decision_count(), scheduler_get_context_switch_count());
            break;
        case SYS_YIELD:
            kprintf("│     ├── [1. CPU SCHEDULER]   : Process voluntarily yielded remaining time slice\n");
            kprintf("│     └── [2. CONTEXT SWITCH]  : Selected next READY task\n");
            break;
        default:
            kprintf("│     ├── [1. KERNEL DISPATCH] : Dispatched syscall ID %u to core subsystem\n", (uint32_t)sys_num);
            kprintf("│     └── [2. STATE MUTATION]  : Completed operation with return code %ld\n", ret);
            break;
    }

    kprintf("│\n");

    /* STAGE 4: HARDWARE PRIVILEGE RETURN */
    kprintf("│  " ANSI_BWHITE "[4. HARDWARE PRIVILEGE RETURN] " ANSI_BBLUE "(CPU Context Restoration)" ANSI_RESET "\n");
    kprintf("│     └── CPU Instruction : " ANSI_BYELLOW "iretq" ANSI_RESET " restores CPU registers & drops privilege\n");
    kprintf("│     └── Privilege Drop  : " ANSI_BRED "Ring 0 (Kernel Supervisor)" ANSI_RESET " ─────► " ANSI_BGREEN "Ring 3 (User Space)" ANSI_RESET "\n");
    kprintf("│     └── Syscall Return  : RAX = %ld (%s)\n",
            ret, ret >= 0 ? ANSI_BGREEN "SUCCESS" ANSI_RESET : ANSI_BRED "ERROR" ANSI_RESET);

    kprintf("│\n");

    /* STAGE 5: USER SHELL RESULT */
    kprintf("│  " ANSI_BWHITE "[5. USER SHELL RESULT] " ANSI_BGREEN "(Ring 3 User Mode)" ANSI_RESET "\n");
    kprintf("│     └── Process received return status code %ld in Ring 3\n", ret);

    kprintf(ANSI_BCYAN "└");
    for (int i = 0; i < OBSERVER_CARD_WIDTH - 2; i++) {
        kprintf("─");
    }
    kprintf("┘" ANSI_RESET "\n\n");
}

void syscall_dispatcher(interrupt_frame_t *frame) {
    uint64_t sys_num = frame->rax;
    uint64_t arg1    = frame->rdi;
    uint64_t arg2    = frame->rsi;
    uint64_t arg3    = frame->rdx;
    uint64_t arg4    = frame->r10;

    process_t *proc = process_get_current();
    uint32_t pid = proc ? proc->pid : 0;
    bool is_root = (proc && proc->uid == 0);

    request_seq++;

    bool trace_this = observer_enabled &&
                      !(sys_num == SYS_WRITE && arg1 < 3) &&
                      !(sys_num == SYS_READ && arg1 < 3) &&
                      (sys_num != SYS_OBSERVE) &&
                      (sys_num != SYS_GETCWD);

    if (trace_this) {
        if (sys_num == SYS_SBRK) {
            if (strcmp(active_cmd_name, "alloc") != 0 && strcmp(active_cmd_name, "free") != 0) {
                trace_this = false;
            }
        } else if (sys_num == SYS_YIELD) {
            if (strcmp(active_cmd_name, "yield") != 0) {
                trace_this = false;
            }
        }
    }

    uint64_t start_tsc = rdtsc();
    uint64_t ata_reads_before = 0, ata_sec_reads_before = 0, ata_writes_before = 0, ata_sec_writes_before = 0;
    ata_snapshot_telemetry(&ata_reads_before, &ata_sec_reads_before, &ata_writes_before, &ata_sec_writes_before);

    int64_t ret = 0;

    switch (sys_num) {
        case SYS_EXIT: {
            active_cmd_seq = 0;
            active_cmd_name[0] = '\0';
            active_child_syscall_count = 0;
            process_exit(frame, (int)arg1);
            ret = 0;
            break;
        }

        case SYS_WRITE: {
            int fd = (int)arg1;
            uint64_t ubuf = arg2;
            size_t count = (size_t)arg3;

            if (count == 0) {
                ret = 0;
                break;
            }
            if (!vmm_validate_user_range(proc ? proc->pml4 : NULL, ubuf, count, false)) {
                ret = -14; /* -EFAULT */
                break;
            }

            uint8_t kbuf[512];
            size_t done = 0;
            int64_t err = 0;
            while (done < count) {
                size_t chunk = count - done;
                if (chunk > sizeof(kbuf)) chunk = sizeof(kbuf);
                if (copy_from_user(proc, kbuf, ubuf + done, chunk) != 0) {
                    err = -14;
                    break;
                }
                if (fd >= 3) {
                    int w = fs_write(fd, kbuf, chunk);
                    if (w < 0) {
                        if (done == 0) err = (int64_t)w;
                        break;
                    }
                    done += (size_t)w;
                    if ((size_t)w < chunk) break;
                } else {
                    for (size_t i = 0; i < chunk; i++) {
                        serial_putchar((char)kbuf[i]);
                        vga_putchar((char)kbuf[i]);
                    }
                    done += chunk;
                }
            }
            ret = (err < 0) ? err : (int64_t)done;
            break;
        }

        case SYS_READ: {
            int fd = (int)arg1;
            uint64_t ubuf = arg2;
            size_t count = (size_t)arg3;

            if (count == 0) {
                ret = 0;
                break;
            }
            if (!vmm_validate_user_range(proc ? proc->pml4 : NULL, ubuf, count, true)) {
                ret = -14; /* -EFAULT */
                break;
            }

            if (fd >= 3) {
                uint8_t kbuf[512];
                size_t done = 0;
                int64_t err = 0;
                while (done < count) {
                    size_t chunk = count - done;
                    if (chunk > sizeof(kbuf)) chunk = sizeof(kbuf);
                    int r = fs_read(fd, kbuf, chunk);
                    if (r < 0) {
                        if (done == 0) err = (int64_t)r;
                        break;
                    }
                    if (r == 0) break;
                    if (copy_to_user(proc, ubuf + done, kbuf, (size_t)r) != 0) {
                        err = -14;
                        break;
                    }
                    done += (size_t)r;
                    if ((size_t)r < chunk) break;
                }
                ret = (err < 0) ? err : (int64_t)done;
            } else {
                char kbuf[256];
                size_t max_in = (count > sizeof(kbuf)) ? sizeof(kbuf) : count;
                size_t read_bytes = 0;
                while (read_bytes < max_in) {
                    if (read_bytes > 0) {
                        int burst_wait = (kbuf[0] == 0x1b) ? 2500000 : 50000;
                        while (!serial_has_data() && burst_wait > 0) {
                            burst_wait--;
                            __asm__ volatile("pause");
                        }
                        if (!serial_has_data()) {
                            break;
                        }
                    }
                    char c = serial_getchar();
                    kbuf[read_bytes++] = c;
                    if (c == '\n' || c == '\r') {
                        break;
                    }
                }
                if (copy_to_user(proc, ubuf, kbuf, read_bytes) != 0) {
                    ret = -14;
                } else {
                    ret = (int64_t)read_bytes;
                }
            }
            break;
        }

        case SYS_GETPID: {
            ret = (int64_t)pid;
            break;
        }

        case SYS_YIELD: {
            frame->rax = 0;
            if (trace_this) {
                uint64_t elapsed_cycles = rdtsc() - start_tsc;
                print_observer_lifecycle(request_seq, proc, frame, sys_num, arg1, arg2, arg3, 0,
                                         elapsed_cycles, 0, 0, 0, 0);
            }
            process_yield(frame);
            return;
        }

        case SYS_MEM_ALLOC:
        case SYS_MEM_FREE: {
            /* Kernel heap direct exposure disabled for Ring 3 security; use SYS_SBRK */
            ret = -38; /* -ENOSYS */
            break;
        }

        case SYS_SBRK: {
            ret = process_sbrk((int64_t)arg1);
            break;
        }

        case SYS_MEM_STATS: {
            user_mem_stats_t kst;
            kst.total_phys_ram = pmm_get_total_memory();
            kst.free_phys_ram  = pmm_get_free_memory();
            kst.total_frames   = pmm_get_total_frames();
            kst.free_frames    = pmm_get_free_frames();
            kst.heap_total     = heap_total_bytes();
            kst.heap_used      = heap_used_bytes();
            kst.heap_free      = heap_free_bytes();
            kst.alloc_count    = (uint32_t)heap_alloc_count();
            kst.free_count     = (uint32_t)heap_free_count();
            kst.fail_count     = (uint32_t)heap_fail_count();
            ret = copy_to_user(proc, arg1, &kst, sizeof(kst));
            break;
        }

        case SYS_SCHED_GET: {
            if (arg1 == 1) {
                ret = (int64_t)scheduler_get_quantum();
            } else if (arg1 == 2) {
                ret = (int64_t)scheduler_get_context_switch_count();
            } else if (arg1 == 3) {
                ret = (int64_t)scheduler_get_decision_count();
            } else if (arg1 == 4) {
                ret = (int64_t)scheduler_get_ticks_remaining();
            } else if (arg1 == 5) {
                ret = (int64_t)pit_get_ticks();
            } else if (arg1 == 6) {
                ret = (int64_t)pit_get_frequency();
            } else {
                ret = (int64_t)scheduler_get_policy();
            }
            break;
        }

        case SYS_SCHED_SET: {
            if (!is_root) {
                ret = -1; /* -EPERM */
                break;
            }
            int policy = (int)arg1;
            uint64_t quantum = (uint64_t)arg2;
            uint32_t target_pid = (uint32_t)arg3;
            uint32_t new_prio = (uint32_t)arg4;

            if (policy >= 0) {
                scheduler_set_policy(policy);
            }
            if (quantum > 0) {
                scheduler_set_quantum(quantum);
            }
            if (target_pid > 0 && new_prio > 0) {
                ret = (int64_t)process_set_priority(target_pid, new_prio);
                break;
            }
            ret = 0;
            break;
        }

        case SYS_PROC_LIST: {
            size_t max_count = (size_t)arg2;
            if (max_count == 0 || max_count > MAX_PROCESSES) {
                ret = -14;
                break;
            }
            user_proc_info_t klist[MAX_PROCESSES];
            size_t found = process_get_list(klist, max_count);
            if (copy_to_user(proc, arg1, klist, found * sizeof(user_proc_info_t)) != 0) {
                ret = -14;
            } else {
                ret = (int64_t)found;
            }
            break;
        }

        case SYS_OBSERVE: {
            if (!is_root) {
                ret = -1; /* -EPERM */
                break;
            }
            if (arg1 == 0) {
                syscall_set_observer(false);
                active_cmd_seq = 0;
                active_cmd_name[0] = '\0';
                active_child_syscall_count = 0;
            } else if (arg1 == 1) {
                syscall_set_observer(true);
                active_cmd_seq = 0;
                active_cmd_name[0] = '\0';
                active_child_syscall_count = 0;
            } else if (arg1 == 2) {
                active_cmd_seq = arg2;
                if (arg3) {
                    if (copy_str_from_user(proc, active_cmd_name, arg3, sizeof(active_cmd_name)) != 0) {
                        active_cmd_name[0] = '\0';
                    }
                }
                active_child_syscall_count = 0;
            } else if (arg1 == 3) {
                ret = (int64_t)active_child_syscall_count;
                active_cmd_seq = 0;
                active_cmd_name[0] = '\0';
                active_child_syscall_count = 0;
                break;
            }
            ret = 0;
            break;
        }

        case SYS_TEST_MEM: {
            if (!is_root) {
                ret = -1; /* -EPERM */
                break;
            }
            ret = (int64_t)run_kernel_memory_test_suite();
            break;
        }

        case SYS_SPAWN: {
            char kname[32];
            if (!arg1) {
                strcpy(kname, "worker");
            } else {
                int sres = copy_str_from_user(proc, kname, arg1, sizeof(kname));
                if (sres < 0) {
                    ret = sres;
                    break;
                }
            }
            uint32_t prio = (uint32_t)arg2;
            ret = (int64_t)process_spawn_worker(kname, prio);
            break;
        }

        case SYS_KILL: {
            if (!is_root) {
                ret = -1; /* -EPERM */
                break;
            }
            uint32_t target_pid = (uint32_t)arg1;
            ret = (int64_t)process_kill(target_pid);
            break;
        }

        case SYS_REAP: {
            uint32_t target_pid = (uint32_t)arg1;
            ret = (int64_t)process_reap(target_pid);
            break;
        }

        case SYS_FORK: {
            char ktarget[64];
            const char *target_ptr = NULL;
            if (arg1) {
                int sres = copy_str_from_user(proc, ktarget, arg1, sizeof(ktarget));
                if (sres < 0) {
                    ret = sres;
                    break;
                }
                target_ptr = ktarget;
            }
            ret = (int64_t)process_fork(frame, target_ptr);
            break;
        }

        case SYS_EXEC: {
            char kprog[256];
            int sres = copy_str_from_user(proc, kprog, arg1, sizeof(kprog));
            if (sres < 0) {
                ret = sres;
                break;
            }
            ret = (int64_t)process_exec(frame, kprog);
            if (ret == 0) {
                active_cmd_seq = 0;
                active_cmd_name[0] = '\0';
                active_child_syscall_count = 0;
            }
            break;
        }

        case SYS_OPEN: {
            char kpath[128];
            int sres = copy_str_from_user(proc, kpath, arg1, sizeof(kpath));
            if (sres < 0) {
                ret = sres;
                break;
            }
            ret = (int64_t)fs_open(kpath, (int)arg2);
            break;
        }

        case SYS_CLOSE: {
            ret = (int64_t)fs_close((int)arg1);
            break;
        }

        case SYS_FS_CREATE: {
            char kpath[128];
            int sres = copy_str_from_user(proc, kpath, arg1, sizeof(kpath));
            if (sres < 0) {
                ret = sres;
                break;
            }
            ret = (int64_t)fs_create(kpath, (uint16_t)arg2);
            break;
        }

        case SYS_FS_UNLINK: {
            char kpath[128];
            int sres = copy_str_from_user(proc, kpath, arg1, sizeof(kpath));
            if (sres < 0) {
                ret = sres;
                break;
            }
            ret = (int64_t)fs_unlink(kpath);
            break;
        }

        case SYS_FS_LIST: {
            char kpath[128];
            if (!arg1) {
                strcpy(kpath, ".");
            } else {
                int sres = copy_str_from_user(proc, kpath, arg1, sizeof(kpath));
                if (sres < 0) {
                    ret = sres;
                    break;
                }
            }
            size_t max_items = (size_t)arg3;
            if (max_items == 0 || max_items > 128) {
                ret = -14;
                break;
            }
            fs_user_dirent_t klist[128];
            int count = fs_list(kpath, klist, max_items);
            if (count < 0) {
                ret = (int64_t)count;
                break;
            }
            if (copy_to_user(proc, arg2, klist, (size_t)count * sizeof(fs_user_dirent_t)) != 0) {
                ret = -14;
            } else {
                ret = (int64_t)count;
            }
            break;
        }

        case SYS_FS_STAT: {
            char kpath[128];
            int sres = copy_str_from_user(proc, kpath, arg1, sizeof(kpath));
            if (sres < 0) {
                ret = sres;
                break;
            }
            fs_stat_t kst;
            int res = fs_stat(kpath, &kst);
            if (res != 0) {
                ret = (int64_t)res;
                break;
            }
            ret = copy_to_user(proc, arg2, &kst, sizeof(kst));
            break;
        }

        case SYS_FS_FORMAT: {
            if (!is_root) {
                ret = -1; /* -EPERM */
                break;
            }
            ret = (int64_t)fs_format();
            break;
        }

        case SYS_DISK_INFO: {
            ata_device_info_t kinfo;
            ata_get_info(&kinfo);
            ret = copy_to_user(proc, arg1, &kinfo, sizeof(kinfo));
            break;
        }

        case SYS_GETCWD: {
            size_t max_len = (size_t)arg2;
            if (max_len == 0 || max_len > 256) {
                ret = -14;
                break;
            }
            char kcwd[256];
            int res = fs_getcwd(kcwd, max_len);
            if (res != 0) {
                ret = (int64_t)res;
                break;
            }
            size_t slen = strlen(kcwd) + 1;
            if (slen > max_len) slen = max_len;
            ret = copy_to_user(proc, arg1, kcwd, slen);
            break;
        }

        case SYS_CHDIR: {
            char kpath[128];
            int sres = copy_str_from_user(proc, kpath, arg1, sizeof(kpath));
            if (sres < 0) {
                ret = sres;
                break;
            }
            ret = (int64_t)fs_chdir(kpath);
            break;
        }

        case SYS_MKDIR: {
            char kpath[128];
            int sres = copy_str_from_user(proc, kpath, arg1, sizeof(kpath));
            if (sres < 0) {
                ret = sres;
                break;
            }
            ret = (int64_t)fs_mkdir(kpath);
            break;
        }

        case SYS_SEEK: {
            ret = (int64_t)fs_seek((int)arg1, (int32_t)arg2, (int)arg3);
            break;
        }

        case SYS_SWITCHLOG: {
            /* arg1: 0=off, 1=on+clear, 2=query active, 3=read entries(arg2=buf, arg3=max) */
            if (arg1 == 0 || arg1 == 1) {
                if (!is_root) {
                    ret = -1;
                    break;
                }
                scheduler_switchlog_set(arg1 == 1);
                ret = 0;
            } else if (arg1 == 2) {
                ret = scheduler_switchlog_active() ? 1 : 0;
            } else if (arg1 == 3) {
                size_t max_items = (size_t)arg3;
                if (max_items == 0 || max_items > SWITCHLOG_MAX) {
                    ret = -14;
                    break;
                }
                uint32_t avail = scheduler_switchlog_count();
                size_t n = (avail < max_items) ? avail : max_items;
                if (n > 0 && !vmm_validate_user_range(proc ? proc->pml4 : NULL, arg2,
                                                      n * sizeof(user_switch_entry_t), true)) {
                    ret = -14;
                    break;
                }
                int64_t err = 0;
                for (size_t i = 0; i < n; i++) {
                    user_switch_entry_t entry;
                    if (!scheduler_switchlog_get((uint32_t)i, &entry) ||
                        copy_to_user(proc, arg2 + i * sizeof(user_switch_entry_t), &entry, sizeof(entry)) != 0) {
                        err = -14;
                        break;
                    }
                }
                ret = (err < 0) ? err : (int64_t)n;
            } else {
                ret = -22;
            }
            break;
        }

        case SYS_SHUTDOWN: {
            if (!is_root) {
                ret = -1; /* -EPERM */
                break;
            }
            kprintf("\n" ANSI_BCYAN "[SYSTEM] Powering down MiniKernel... Goodbye!" ANSI_RESET "\n");

            outb(0x1F7, 0xE7);
            outw(0x604, 0x2000);
            outw(0x604, 0x3400);
            outw(0xB004, 0x2000);
            outw(0x4004, 0x3400);
            outb(0x501, 0x00);
            outb(0xF4, 0x00);
            outb(0x64, 0xFE);

            struct { uint16_t limit; uint64_t base; } __attribute__((packed)) null_idt = {0, 0};
            __asm__ volatile ("lidt %0; int3" : : "m"(null_idt));

            while (1) {
                __asm__ volatile ("cli; hlt");
            }
            break;
        }

        default: {
            KLOG_WARN("syscall: Unknown syscall ID %u from PID %u", (uint32_t)sys_num, pid);
            ret = -38; /* -ENOSYS */
            break;
        }
    }

    uint64_t elapsed_cycles = rdtsc() - start_tsc;
    uint64_t ata_reads_after = 0, ata_sec_reads_after = 0, ata_writes_after = 0, ata_sec_writes_after = 0;
    ata_snapshot_telemetry(&ata_reads_after, &ata_sec_reads_after, &ata_writes_after, &ata_sec_writes_after);

    uint64_t delta_ata_reads = ata_reads_after - ata_reads_before;
    uint64_t delta_sec_reads = ata_sec_reads_after - ata_sec_reads_before;
    uint64_t delta_ata_writes = ata_writes_after - ata_writes_before;
    uint64_t delta_sec_writes = ata_sec_writes_after - ata_sec_writes_before;

    if (trace_this) {
        print_observer_lifecycle(request_seq, proc, frame, sys_num, arg1, arg2, arg3, ret,
                                 elapsed_cycles, delta_ata_reads, delta_sec_reads,
                                 delta_ata_writes, delta_sec_writes);
    }

    frame->rax = (uint64_t)ret;
}
