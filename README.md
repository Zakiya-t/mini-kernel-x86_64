# Unified Educational MiniKernel (x86-64)

> A bootable 64-bit x86-64 operating system written in C and NASM assembly with hardware-enforced Ring 0 / Ring 3 isolation, per-process virtual address spaces, a persistent inode filesystem (MiniFS v2), an ELF64 loader, preemptive multi-policy scheduling, and an independent Ring 3 user shell (`MyShell`).

---

## System Specifications

- **Architecture:** Pure `x86-64` (AMD64 / Intel 64 Long Mode)
- **Privilege & Memory Isolation:** Ring 0 (Kernel Supervisor) vs. Ring 3 (User Mode) via GDT/TSS (`RSP0`), `IRETQ`, and per-process 4-level `PML4` page tables
- **Virtual Memory Layout:**
  - `0x0000000000000000 – 0x000000003FFFFFFF` (`0–1 GiB`): Kernel identity map (**Supervisor-only**, no `PAGE_USER`)
  - `0x0000000040000000+` (`1 GiB`): Ring 3 ELF64 user code, `.rodata`, `.data`, `.bss` (per-process `PML4`)
  - `0x0000000060000000 – 0x0000000070000000`: Per-process Ring 3 user heap (`SYS_SBRK`)
  - `0x00007FFFF0000000 – 0x00007FFFF0010000`: Per-process 64 KiB Ring 3 user stack (`16 × 4 KiB` pages)
- **Bootloader:** Multiboot 1 specification (GRUB 2 ISO)
- **Guest RAM & Storage:** `512 MiB` RAM, `1 GiB` ATA PIO virtual disk (`disk.img`) with `16 MiB` MiniFS v2 partition at LBA `2048`
- **Timer & Console:** `8254 PIT` @ `100 Hz` (`10 ms` tick), `8259 PIC`, COM1 UART 16550A (`0x3F8`), VGA text mode (`0xB8000`)

---

## Project Structure

```text
.
├── Makefile                        # Kernel + ISO + disk + MyShell build & QEMU runner
├── linker.ld                       # Kernel ELF64 linker script (loaded at 1 MiB)
├── disk.img                        # 1 GiB virtual ATA disk image (MiniFS v2)
├── boot/
│   └── boot.asm                    # Multiboot header, CPUID long-mode check, early paging, 32->64 jump
├── include/
│   ├── types.h, stdint.h, stddef.h, stdbool.h, string.h
│   ├── elf.h                       # ELF64 header & PT_LOAD definitions
│   ├── ansi_colors.h               # ANSI terminal escape colors
│   └── syscall_nums.h              # Shared syscall IDs (1..33) and ABI structs
├── kernel/
│   ├── arch/x86_64/
│   │   ├── cpu.h, io.h             # CR0/CR2/CR3/CR4, MSRs, CPUID, RDTSC, port I/O
│   │   ├── gdt.c / gdt.h / gdt_asm.asm   # 64-bit GDT (Ring 0 & Ring 3) + TSS RSP0
│   │   ├── idt.c / idt.h / idt_asm.asm   # 64-bit IDT (32 exceptions, 16 IRQs, vector 0x80 gate)
│   │   ├── pic.c / pic.h           # 8259 PIC remapping (vectors 0x20..0x2F)
│   │   ├── pit.c / pit.h           # 8254 PIT timer driver (100 Hz)
│   │   ├── serial.c / serial.h     # COM1 UART 16550A driver
│   │   └── vga.c / vga.h           # VGA 80x25 text console driver
│   ├── memory/
│   │   ├── pmm.c / pmm.h           # Multiboot-backed 4 KiB frame bitmap allocator
│   │   ├── vmm.c / vmm.h           # 4-level PML4 VMM, per-process cloning/cleanup, user range validation
│   │   └── heap.c / heap.h         # 16 MiB Ring 0 kernel heap (boundary-tag + overflow checks)
│   ├── process/
│   │   ├── process.c / process.h   # PCB table, isolated fork/exec/reap, sbrk, RR/Priority/FCFS, switchlog
│   │   └── context_switch.asm      # Ring 3 entry via IRETQ
│   ├── drivers/
│   │   └── ata.c / ata.h           # ATA PIO LBA28 disk driver + cache flush & telemetry
│   ├── fs/
│   │   └── fs.c / fs.h             # MiniFS v2 inode FS (direct, indirect, double-indirect blocks, per-process FDs)
│   ├── exec/
│   │   └── elf_loader.c / elf_loader.h   # Streaming ELF64 loader into isolated per-process PML4
│   ├── syscall/
│   │   └── syscall.c / syscall.h   # int 0x80 dispatcher, copy_from/to_user, uid checks, lifecycle observer
│   └── core/
│       ├── kmain.c                 # Kernel bootstrap; loads /bin/myshell from disk into Ring 3
│       ├── kprintf.c / kprintf.h   # Formatted kernel logging
│       ├── multiboot.c / multiboot.h
│       └── string.c
├── myshell-indp/                   # Independent Ring 3 user-space shell (/bin/myshell)
│   ├── linker.ld                   # User-space ELF64 link base (0x40000000)
│   ├── Makefile
│   ├── libc/                       # Freestanding user-space C library (crt0, sbrk malloc/free, stdio, unistd, stat, dirent)
│   └── src/                        # Lexer, parser, executor, UI, built-ins (ls, cat, nano, top, sysinfo, lscpu, demos, etc.)
└── scripts/
    ├── install_shell.py            # Formats disk.img if needed and installs myshell.elf -> /bin/myshell
    ├── minifs_tool.py              # Python MiniFS v2 disk utility
    ├── export_fs.py                # Extracts MiniFS contents to exported_fs/
    └── test_model2.py              # Automated QEMU verification script
```

---

## Core Architecture & Security Boundaries

1. **True Ring 0 / Ring 3 Memory Isolation:**
   - The `0–1 GiB` physical identity map is Supervisor-only (`PAGE_USER` is never set below `0x40000000`), preventing Ring 3 code from reading or modifying kernel code, page tables, GDT/IDT, or the kernel heap.
   - Each Ring 3 process runs in its own `PML4` (`CR3` switched on context switch and `exec`), `fork()` clones the full user address space via `vmm_clone_address_space()`, and `process_reap()` frees all user stacks, heap pages, ELF segments, and page-table frames.
2. **User-Space Heap (`SYS_SBRK`):**
   - `libc` (`malloc` / `free` / `realloc` / `calloc`) manages a per-process user heap at `0x60000000+` via `SYS_SBRK` (`32`).
   - Direct kernel heap syscalls (`SYS_MEM_ALLOC` / `SYS_MEM_FREE`) are disabled (`-ENOSYS`).
3. **Validated Syscall Gate (`int 0x80`) & Per-Process FDs:**
   - All user pointers are verified against the calling process's page tables (`vmm_validate_user_range`, `copy_from_user`, `copy_to_user`, `copy_str_from_user`) before kernel access.
   - Open file descriptors (`fd_table`) live per process inside `process_t`, with `O_RDONLY`/`O_WRONLY` enforcement and automatic cleanup on `process_exit()` / `process_kill()`.
   - Privileged operations (`SYS_SCHED_SET`, `SYS_OBSERVE`, `SYS_TEST_MEM`, `SYS_KILL`, `SYS_FS_FORMAT`, `SYS_SHUTDOWN`) require `uid == 0`.
4. **Preemptive Multi-Policy Scheduling & Switch Telemetry:**
   - `100 Hz` PIT preemption supports **Round Robin (`RR`)**, **Priority Preemptive (`PRIORITY`)**, and **First-Come First-Served (`FCFS`)** policies with configurable quantum, plus a 128-entry kernel context-switch log (`SYS_SWITCHLOG`).

---

## Interactive User Shell Commands (`MyShell`, Ring 3)

| Command | Description | Kernel / Hardware Mechanism |
|---|---|---|
| `whoami` | Show PID, user (`root`), and CPU ring | Reads `CS` (`0x0023`, Ring 3) and `SYS_GETPID` |
| `sysinfo` | Full OS, memory, scheduler, disk dashboard | `SYS_MEM_STATS`, `SYS_SCHED_GET`, `SYS_PROC_LIST`, `SYS_DISK_INFO` |
| `lscpu` | CPU vendor, brand, stepping, hypervisor | Direct Ring 3 `CPUID` + `uname` |
| `ps` / `top [-n N]` | Active process table & live monitor | `SYS_PROC_LIST`, `SYS_SCHED_GET`, `SYS_MEM_STATS` |
| `sched` | Inspect/switch RR, Priority, FCFS, quantum, prio | `SYS_SCHED_GET` / `SYS_SCHED_SET` |
| `schedviz` | Visual time-slice progress bar & process queue | `SYS_SCHED_GET` (read-only slice/ticks/Hz) + `SYS_PROC_LIST` |
| `stress [1-8 \| prio]` | Fork Ring 3 workers, measure ticks & switches | `SYS_FORK`, `SYS_SCHED_SET`, `SYS_PROC_LIST`, `SYS_YIELD`, `SYS_REAP` |
| `switchlog [on\|off\|show]` | Record & display context switches (`From -> To`) | `SYS_SWITCHLOG` ring-buffer copy |
| `mem` | RAM usage bar, physical frames, kernel heap stats | `SYS_MEM_STATS` |
| `alloc <bytes>` / `free <hex>` | Allocate/free inside Ring 3 user heap | User `malloc` / `free` backed by `SYS_SBRK` |
| `memtest` | Run kernel PMM & heap verification suite | `SYS_TEST_MEM` (`uid == 0`) |
| `calc <a> <op> <b>` | Decimal/hex `+ - * / % ^` & `and or xor shl shr not` | Pure Ring 3 user-space computation |
| `ls`, `cat`, `cd`, `pwd`, `mkdir`, `touch`, `write`, `nano` | Persistent file & directory operations | `SYS_OPEN`, `SYS_READ`, `SYS_WRITE`, `SYS_SEEK`, `SYS_FS_*`, `SYS_CHDIR`, `SYS_MKDIR` |
| `diskinfo` | ATA hardware drive model, sectors, MiniFS status | `SYS_DISK_INFO` |
| `spawn [name]`, `kill <pid>`, `reap <pid>`, `yield` | Spawn/manage Ring 3 tasks and yield CPU | `SYS_SPAWN`, `SYS_KILL`, `SYS_REAP`, `SYS_YIELD` |
| `observe on\|off` | Live 5-stage `int 0x80` syscall lifecycle tracer | `SYS_OBSERVE` (`uid == 0`) |
| `echo`, `clear`, `history`, `type`, `help`, `shutdown`, `exit` | Shell utilities and ACPI power off | `SYS_WRITE`, `SYS_SHUTDOWN` |

---

## Build & Run (WSL Ubuntu / Linux)

From `/mnt/e/AxiomX-OS/kernel-shell`:

```bash
# Build kernel.bin, bootable GRUB ISO, disk.img, and install /bin/myshell
make

# Run headless in QEMU on serial stdio
make qemu

# Or run with QEMU graphical VGA window + serial stdio
make qemu-display

# Clean build artifacts
make clean
```

*(In `make qemu`, type `exit` or `shutdown` inside `MyShell` for clean ACPI power-off.)*
