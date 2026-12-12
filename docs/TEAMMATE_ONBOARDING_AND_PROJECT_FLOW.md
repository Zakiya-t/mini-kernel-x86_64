# Teammate Onboarding & AI Context Brief — `mini-kernel-x86_64`

> **How to use this document:** Share this file directly with teammates (**Bhavana B**, **Pradeep B**, **Vikitha R**) or paste its contents into any AI assistant. It explains **from scratch** what the project is, how everything works end-to-end, what files exist right now, what every teammate owns (`E1`–`E4`), and what has been built and verified.

---

## 1. Plain-English Overview (Start Here)

**Project Title:** Mini Kernel with Process, Memory & File Management (`mini-kernel-x86_64`)  
**Theme:** System Software and Development Tools (Team 14 — Guide: Ms. Arundati Aralimatti)

We did **NOT** build an OS simulation in Python/Java or a Linux wrapper shell.  
We built a **real, bare-metal 64-bit x86-64 Operating System Kernel** (`kernel.bin`) + an **independent Ring 3 User Shell** (`myshell.elf`) that boots inside QEMU's emulated x86-64 virtual PC with **zero Windows or Ubuntu OS interference**.

### Why You See 4 Build Files (`.bin`, `.iso`, `.elf`, `.img`)
Think of a real laptop:
1. **`bin/kernel.bin`** *(Ring 0 OS Kernel — like Linux `vmlinuz` / Windows `ntoskrnl.exe`)*: Compiled from `boot/boot.asm` + `kernel/**/*.c` using `linker.ld` at physical `1 MiB` (`0x100000`). Runs in privileged Kernel Mode (Ring 0).
2. **`bin/minikernel.iso`** *(Bootable Installer CD — like an Ubuntu Boot ISO)*: `grub-mkrescue` packages GRUB bootloader (`iso/boot/grub/grub.cfg`) + a copy of `kernel.bin` so QEMU's BIOS can boot it.
3. **`myshell-indp/myshell.elf`** *(Ring 3 User App — like `/bin/bash` or `cmd.exe`)*: Compiled **completely separately** (`-ffreestanding -nostdinc -nostdlib`) with `myshell-indp/linker.ld` at virtual `0x01000000`. It has zero Linux/Windows libraries.
4. **`disk.img`** *(1 GiB Persistent Virtual Hard Drive — like `C:\` / `/dev/sda`)*: Formatted with our custom filesystem (**MiniFS v2**, magic `0x4D494E32`). `scripts/install_shell.py` writes `myshell.elf` onto this drive at **`/bin/myshell`**.

> **Key Takeaway:** The Kernel (`kernel.bin`) and Shell (`myshell.elf`) are NEVER linked into one file. At boot, GRUB starts `kernel.bin` from `minikernel.iso`, and then `kernel.bin` reads `disk.img` over ATA hardware ports (`0x1F0`) to load `/bin/myshell` into Ring 3 User Mode!

---

## 2. Exact Repository Map (Where Current Code Lives)

*(Note: Ignore the older `README.md` text that mentions `user/shell.c`—the active independent Ring 3 shell is `myshell-indp/`, and `user/` has been replaced.)*

```text
e:\kernel-shell\
├── Makefile                  # Builds kernel -> bin/kernel.bin, ISO -> bin/minikernel.iso, calls myshell-indp + install_shell.py
├── linker.ld                 # Links Ring 0 kernel at 0x100000 (places .multiboot in first 8 KiB)
├── boot/boot.asm             # Multiboot header -> CPUID check -> early 1GiB paging -> 32-bit to 64-bit Long Mode -> kmain()
├── include/
│   ├── syscall_nums.h        # Shared syscall IDs (1..31) & structs between Kernel and Ring 3 Shell
│   ├── elf.h, types.h, string.h, stdint.h, stddef.h, stdbool.h, ansi_colors.h
├── kernel/                   # RING 0 KERNEL SPACE
│   ├── core/                 # kmain.c (boot sequence), kprintf.c, multiboot.c, string.c
│   ├── arch/x86_64/          # gdt.c/asm (Ring 0/3 + TSS.RSP0), idt.c/asm (Exceptions + IRQs + int 0x80),
│   │                         # pic.c (IRQ remap 32-47), pit.c (100Hz clock), serial.c (0x3F8), vga.c (0xB8000), io.h, cpu.h
│   ├── process/              # [E1] process.h/c (64 PCBs, RR/Priority/FCFS, fork/exec/kill/reap), context_switch.asm (iretq)
│   ├── exec/                 # [E1/E3] elf_loader.h/c (reads ELF64 from MiniFS disk & maps segments into RAM)
│   ├── memory/               # [E2] pmm.c (4-KiB frame bitmap), vmm.c (4-level PML4 paging), heap.c (16 MiB boundary-tag heap)
│   ├── drivers/              # [E3] ata.h/c (LBA28 PIO IDE disk driver on ports 0x1F0-0x1F7 + ATA telemetry)
│   ├── fs/                   # [E3] fs.h/c (MiniFS v2: superblock, 256 inodes, direct + indirect blocks, dir entries, FDs)
│   └── syscall/              # [E4 + Gateway] syscall.h/c (int 0x80 dispatcher, pointer validation, live observer cards, RDTSC)
├── myshell-indp/             # RING 3 INDEPENDENT USER SHELL (NO LINUX / WINDOWS LIBS)
│   ├── Makefile              # Compiles freestanding libc + shell into build/*.o -> myshell.elf
│   ├── linker.ld             # Links shell at virtual 0x01000000 (ENTRY _start)
│   ├── libc/                 # crt0.asm (_start -> main), syscall.c (int $0x80), stdio.c, unistd.c, dirent.c, stat.c, stdlib.c, term.c
│   └── src/                  # main.c (REPL), lexer.c, parser.c, executor.c, ui.c, shell.c + builtins/*.c
├── scripts/
│   ├── install_shell.py      # Formats disk.img if needed & writes myshell.elf -> /bin/myshell on MiniFS
│   ├── minifs_tool.py        # Python MiniFS v2 tool
│   └── test_model2.py        # Automated QEMU end-to-end verification suite
└── docs/                     # Sprint 1 Handbook (.docx), architecture/ER/algorithm/security diagrams (.png), AI Mentor guide
```

---

## 3. Team Engine Ownership (`E1`–`E4` + Supporting Shell)

| Engine | Name & Owner | What It Does & Exact Code Files |
| :--- | :--- | :--- |
| **E1** | **Process Management Engine**<br>*(Owner: **Bhavana B**, `01FE24BCI036`)* | Manages the 64-slot `process_t` PCB table (`PID 0` idle, `PID 1` `myshell`), lifecycle states (`EMBRYO`, `READY`, `RUNNING`, `BLOCKED`, `TERMINATED`), runtime-switchable schedulers (**Round Robin** `50 ms`, **Priority Preemptive `1–10`**, **FCFS**), `fork`/`exec`/`spawn`/`kill`/`reap`/`yield`, ELF64 loading (`elf_loader.c`), and Ring 0 $\leftrightarrow$ Ring 3 switching (`iretq` + `TSS.RSP0`).<br>**Files:** `kernel/process/process.c`, `kernel/process/context_switch.asm`, `kernel/exec/elf_loader.c`. |
| **E2** | **Memory Management Engine**<br>*(Owner: **Pradeep B**, `01FE24BCI040`)* | **PMM:** Manages ~511 MiB (`131,040` frames) of 4-KiB physical frames using a `uint64_t` bitmap (`pmm.c`) with alignment, bounds, and double-free checks. **VMM:** Manages 4-level x86-64 page tables (`PML4 -> PDPT -> PD -> PT`, `invlpg`, `PAGE_USER`). **Heap:** 16 MiB First-Fit allocator (`kmalloc`/`kfree`) using magic boundary tags (`0xDEADBEEF`/`0xCAFEBABE`) for $O(1)$ coalescing & double-free defense.<br>**Files:** `kernel/memory/pmm.c`, `kernel/memory/vmm.c`, `kernel/memory/heap.c`. |
| **E3** | **File Management Engine (MiniFS)**<br>*(Owner: **Vikitha R**, `01FE24BCI055`)* | Persistent **MiniFS v2** (`0x4D494E32`) starting at `LBA 2048` on 1 GiB `disk.img`: `1024 B` blocks (`16,384` total), `256` 64-byte inodes (`direct[8]` + single `indirect` `256` ptrs + `double_indirect` `65,536` ptrs = ~64.25 MiB max file), `32 B` `fs_dirent_t` directory entries, 32 open file descriptors (`open`/`read`/`write`/`seek`/`close`/`mkdir`/`unlink`), backed by direct ATA PIO LBA28 hardware I/O (`0x1F0`–`0x1F7`).<br>**Files:** `kernel/fs/fs.c`, `kernel/drivers/ata.c`. |
| **E4** | **Kernel Observability & Performance Engine**<br>*(Owner: **Zakiya T**, `01FE24BCI038`)* | Captures live Ring 3 $\rightarrow$ Ring 0 $\rightarrow$ Kernel Subsystems $\rightarrow$ `iretq` syscall lifecycle trace cards (`observe on`), measures hardware `rdtsc()` cycles in `syscall_dispatcher()`, tracks ATA read/write sector deltas (`ata_snapshot_telemetry`), tracks directory traversal metadata (`fs_list_telemetry_t`), and surfaces scheduler switch/decision metrics.<br>**Files:** `kernel/syscall/syscall.c`, `kernel/drivers/ata.c`. |
| **Support** | **Independent User Shell (`myshell-indp`)** | Supporting learner interface (NOT a 5th engine). Links against custom freestanding `libc` and issues all 31 syscalls exclusively via `int $0x80` (`cd 80`).<br>**Files:** `myshell-indp/src/`, `myshell-indp/libc/`. |

---

## 4. Complete End-to-End Execution Flow (Boot $\rightarrow$ Shell Command $\rightarrow$ Preemption)

### Phase A: Power-On & Kernel Boot
1. **QEMU + GRUB:** QEMU boots `bin/minikernel.iso`. GRUB reads `iso/boot/grub/grub.cfg`, loads `bin/kernel.bin` into RAM at `0x100000`, and jumps to `_start` in `boot/boot.asm` (`0x2BADB002` Multiboot handshake).
2. **32-bit $\rightarrow$ 64-bit Long Mode (`boot/boot.asm`):** Verifies `CPUID` and 64-bit support, sets up early 1 GiB identity paging (`boot_pml4 -> boot_pdpt -> boot_pd`), enables `CR4.PAE` + `EFER.LME` + `CR0.PG`, far-jumps to 64-bit mode, and calls `kmain()`.
3. **Hardware & Subsystems Init (`kernel/core/kmain.c`):**
   * `serial_init()` (`0x3F8`) & `vga_init()` (`0xB8000`) $\rightarrow$ prints boot banner.
   * `gdt_init()` (Ring 0/3 segments + `TSS`), `idt_init()` (32 exceptions, 16 IRQs, `0x80` trap gate `DPL=3`), `pic_init()` (remaps IRQs to `32–47`), `pit_init(100)` (`IRQ0` every `10 ms`).
   * `pmm_init()` (scans Multiboot RAM map $\rightarrow$ `511 MiB` bitmap), `vmm_init()` (4-level PML4), `heap_init(16 MiB)`.
   * `syscall_init()` (`int 0x80`), `process_init()` (`PID 0 kernel_idle`), `fs_init()` (initializes ATA drive `QEMU HARDDISK` & mounts MiniFS on `disk.img`).

### Phase B: Loading `/bin/myshell` & Dropping to Ring 3
4. `kmain()` calls `process_create("myshell", NULL, 5, 3)` (`PID 1`, Ring 3) and `elf_load("/bin/myshell", ...)`:
   * Reads ELF64 headers/segments off `disk.img` via MiniFS (`E3`) + ATA PIO (`0x1F0`).
   * Allocates 4-KiB frames (`E2`) and maps `.text`/`.rodata`/`.data`/stack at `0x01000000` with `PAGE_USER`.
5. `sti()` enables hardware interrupts, and `process_enter_user_mode()` sets `TSS.RSP0` and executes **`iretq`** (`context_switch.asm`), dropping CPU privilege from **Ring 0 (`CS=0x08`)** to **Ring 3 (`CS=0x23`)**.
6. User execution starts at `_start` (`myshell-indp/libc/src/crt0.asm`) $\rightarrow$ `main()` (`myshell-indp/src/main.c`), displaying the interactive `root:~ ❯` prompt.

### Phase C: What Happens When You Type Any Command (Example: `ps` or `ls` or `mem`)
7. `main()` reads input (`fgets` $\rightarrow$ `SYS_READ` on `fd 0`), lexes & parses it (`lexer.c` / `parser.c`), and `executor.c` dispatches the builtin or external ELF binary.
8. Inside `libc` (`myshell-indp/libc/src/syscall.c`), `sys_call()` puts the syscall number in `RAX` (`1..31`), arguments in `RDI/RSI/RDX/R10`, and runs **`int $0x80`**.
9. CPU hardware traps through IDT Gate `128`, switches to `TSS.RSP0` (Ring 0 kernel stack), and calls `syscall_dispatcher()` (`kernel/syscall/syscall.c`):
   * Snapshots `rdtsc()` and ATA counters (`E4`).
   * Validates user pointers (`< 0x0000800000000000`, else `-EFAULT`).
   * Runs the target engine (`E1` `process_get_list`, `E2` `pmm`/`heap`, or `E3` `fs_list`/`ata`).
   * If `observe on` is active, prints a 5-stage Ring 3 $\rightarrow$ `int 0x80` $\rightarrow$ Kernel Subsystems $\rightarrow$ `iretq` lifecycle card.
   * Writes return code into `frame->rax` and runs **`iretq`** back to Ring 3.
10. To print output, `printf` invokes `SYS_WRITE (2)`, pushing characters directly to UART `0x3F8` and VGA `0xB8000`.

### Phase D: Background Preemption (`IRQ0` every 10 ms)
11. Every `10 ms`, 8254 PIT fires `IRQ0` $\rightarrow$ `pit_irq_handler()` $\rightarrow$ `scheduler_tick(frame)`:
    * Increments `current_proc->cpu_ticks`.
    * In **RR** or **Priority**, decrements `time_slice`; when `0`, selects the next `READY` PCB, saves `*frame`, updates `current_proc` & `TSS.RSP0`, restores `*frame`, and `iretq` switches execution seamlessly.

---

## 5. How to Build, Run & Verify Everything (WSL Ubuntu Commands)

Run inside `/mnt/e/kernel-shell` in Ubuntu (WSL2):
```bash
# Clean build of independent user shell (outputs .o into myshell-indp/build/)
make -C myshell-indp clean && make -C myshell-indp all

# Install /bin/myshell onto disk.img, build kernel.bin + minikernel.iso, and boot QEMU
make qemu

# Run full automated QEMU end-to-end verification suite
python3 scripts/test_model2.py
```

**Working Interactive Commands in `myshell`:**  
`whoami`, `lscpu`, `sysinfo`, `ps`, `top -n 1`, `mem`, `memtest`, `alloc <bytes>`, `free <hex>`, `sched [rr|priority|fcfs|quantum|prio]`, `spawn [name]`, `kill <pid>`, `reap <pid>`, `yield`, `diskinfo`, `ls`, `cd`, `pwd`, `mkdir`, `touch`, `write`, `cat`, `nano`, `observe on|off`, `help`, `exit` / `shutdown`.

---

## 6. Current Project Status & Remaining S1/S2 Integration Items

* **Completed & Verified (`test_model2.py` passing 100%):**
  * Pure 64-bit Long Mode kernel, GDT/IDT/PIC/PIT, PMM + 4-level PML4 VMM + 16 MiB Heap (`memtest` double-free safe), persistent MiniFS v2 on ATA `disk.img`, independent Ring 3 ELF64 shell (`myshell.elf`) with `.o` files cleanly separated into `myshell-indp/build/`, 31 `int $0x80` syscalls, runtime-configurable scheduler (`RR`/`Priority`/`FCFS`), live `observe on` cards, and host-independent `sysinfo`/`top`/`lscpu`.
* **4 Known Remaining Integration Refinements (From SRS Audit):**
  1. Call `vmm_switch_address_space(current_proc->pml4)` inside `scheduler_tick()` and `process_yield()` so `CR3` swaps per process on every context switch.
  2. Associate `file_descriptor_t` (`kernel/fs/fs.h`) with `owner_pid` (`FR-06`) instead of a single shared global `fd_table[32]`.
  3. Add shell `learn` (`FR-11`) and `verify` (`FR-12`) built-ins inside `myshell-indp`.
  4. Print the already-captured `rdtsc()` elapsed cycles and ATA sector deltas in `print_observer_lifecycle()` (currently suppressed with `(void)` casts) and optionally store an inspectable `E4` event ring buffer (`FR-08`).
