# Complete Start-to-Finish Project Walkthrough: `mini-kernel-x86_64`

**Theme:** System Software and Development Tools  
**Artefact:** Mini Kernel with Process, Memory & File Management  
**Target Architecture:** Pure 64-bit x86-64 (Long Mode) with Ring 0 / Ring 3 Privilege Separation

---

## 1. The Big Picture (From Basics)

Normally, programs you write in C or Python run *on top* of Windows or Linux—Windows/Linux owns the CPU, RAM, and disk, and gives your app safe wrappers.

In this project (**`mini-kernel-x86_64`**), we replaced Windows/Linux entirely inside a virtual PC (QEMU). We built **two completely separate executable programs from scratch**:
1. **The Operating System Kernel (`bin/kernel.bin`, Ring 0):** Boots straight off firmware/GRUB, takes full control of hardware (CPU registers, memory page tables, timer chip, serial/VGA screen, hard disk controller).
2. **The User Shell (`myshell-indp/myshell.elf`, Ring 3):** A completely independent application stored on our virtual hard drive (`disk.img` at `/bin/myshell`). It runs unprivileged in User Mode and must send hardware traps (`int $0x80`) to ask the kernel for anything (memory, processes, files, screen output).

Because QEMU emulates physical silicon chips (`x86-64 CPU`, `512 MiB RAM`, `8254 PIT`, `8259 PIC`, `16550A UART`, `IDE ATA Disk`), **neither Windows nor Ubuntu touches your kernel or shell at runtime**. Ubuntu/WSL is only used as your *factory* (compiler & ISO builder).

---

## 2. Tech Stack, Tools & Build Configurations (And WHY Each Exists)

| Tool / Flag | Where Configured | Exact Technical Purpose |
| :--- | :--- | :--- |
| **`nasm -f elf64`** | [Makefile](file:///e:/kernel-shell/Makefile), [myshell-indp/Makefile](file:///e:/kernel-shell/myshell-indp/Makefile) | Assembles raw CPU instruction files (`.asm` for booting, GDT/IDT loading, register context switching, `crt0` entrypoint) into 64-bit ELF objects. |
| **`gcc -m64`** | Both Makefiles | Compiles C11 (`-std=gnu11`) source files into 64-bit x86-64 machine code. |
| **`-ffreestanding -fno-builtin -nostdlib -nostdinc`** | Both Makefiles | **Critical OS flags:** Strictly forbids GCC from using host Windows (`kernel32.dll`) or Ubuntu (`glibc`) headers, startup files, or syscalls. Everything (`printf`, `malloc`, `open`, `fork`, `memcpy`) is coded by us from scratch. |
| **`-mno-red-zone`** | Both Makefiles | Disables the System V AMD64 128-byte stack "red zone" below `RSP`. Prevents hardware interrupts (`IRQ0`, `#PF`) from silently overwriting local variables on the stack. |
| **`-mno-mmx -mno-sse -mno-sse2`** | Kernel [Makefile](file:///e:/kernel-shell/Makefile#L11) | Prevents the Ring 0 kernel from emitting floating-point/vector registers that aren't saved across fast interrupt handlers. |
| **`ld -n -T linker.ld -m elf_x86_64`** | Root [Makefile](file:///e:/kernel-shell/Makefile#L16) & [linker.ld](file:///e:/kernel-shell/linker.ld) | Links all kernel `.o` files (`build/**/*.o`) into `bin/kernel.bin` starting at physical `1 MiB` (`0x100000`), placing `.multiboot` inside the first `8 KiB` for GRUB. |
| **`-Wl,-T,linker.ld -no-pie`** | [myshell-indp/Makefile](file:///e:/kernel-shell/myshell-indp/Makefile#L8) & [myshell-indp/linker.ld](file:///e:/kernel-shell/myshell-indp/linker.ld) | Links all user shell `.o` files (`myshell-indp/build/**/*.o`) separately at virtual base **`0x01000000` (16 MiB)** into `myshell.elf`. |
| **`grub-mkrescue` + [grub.cfg](file:///e:/kernel-shell/iso/boot/grub/grub.cfg)** | Root [Makefile](file:///e:/kernel-shell/Makefile#L82-L85) | Bundles GRUB bootloader + `bin/kernel.bin` into a real bootable CD image **`bin/minikernel.iso`**. |
| **`scripts/install_shell.py` + `minifs_tool.py`** | [install_shell.py](file:///e:/kernel-shell/scripts/install_shell.py) | Host Python tool that ensures `disk.img` (1 GiB raw drive) is formatted with MiniFS v2 (`0x4D494E32`) and writes `myshell.elf` onto disk at `/bin/myshell`. |
| **`qemu-system-x86_64`** | Root [Makefile](file:///e:/kernel-shell/Makefile#L96-L99) | Software-emulated (TCG) x86-64 motherboard running `bin/minikernel.iso` (`-cdrom`) + `disk.img` (`-drive`) + `512M` RAM + COM1 stdio serial (`-serial chardev:char0`). |

---

## 3. Complete File-to-Concept Connection Map

### A. Boot & Hardware Architecture Layer (COA Foundation)
* **[boot/boot.asm](file:///e:/kernel-shell/boot/boot.asm):** Starts in 32-bit Protected Mode (`_start` checked by Multiboot magic `0x2BADB002`), verifies CPUID & 64-bit Long Mode (`LM`), builds early 1 GiB identity page tables (`PML4 -> PDPT -> PD`), sets `CR4.PAE`, `IA32_EFER.LME`, `CR0.PG`, far-jumps into 64-bit mode, and calls `kmain()`.
* **[kernel/arch/x86_64/gdt.c](file:///e:/kernel-shell/kernel/arch/x86_64/gdt.c) & `gdt_asm.asm`:** Defines Global Descriptor Table selectors (`0x08` Ring 0 Code, `0x10` Ring 0 Data, `0x1B` Ring 3 Data, `0x23` Ring 3 Code) + 64-bit TSS (`RSP0`) so hardware knows which trusted kernel stack to load when Ring 3 interrupts occur.
* **[kernel/arch/x86_64/idt.c](file:///e:/kernel-shell/kernel/arch/x86_64/idt.c) & `idt_asm.asm`:** Installs 256 Interrupt Descriptor Table gates (`0–31` CPU Exceptions `#DE/#GP/#PF`, `32–47` Hardware IRQs, `128 / 0x80` Ring-3 callable `DPL=3` Syscall Gate). Enforces **Exception Confinement** (`#PF`/`#GP` inside Ring 3 kills only the faulting process via `process_exit`).
* **[kernel/arch/x86_64/pic.c](file:///e:/kernel-shell/kernel/arch/x86_64/pic.c):** Remaps 8259 Dual PIC (`0x20`/`0xA0`) IRQs `0–15` to IDT vectors `32–47` so hardware timers don't collide with CPU exceptions.
* **[kernel/arch/x86_64/pit.c](file:///e:/kernel-shell/kernel/arch/x86_64/pit.c):** Programs 8254 timer chip (`0x40`/`0x43`) to `100 Hz` (`10 ms` tick), invoking `scheduler_tick()` on every `IRQ0`.
* **[kernel/arch/x86_64/serial.c](file:///e:/kernel-shell/kernel/arch/x86_64/serial.c) & [vga.c](file:///e:/kernel-shell/kernel/arch/x86_64/vga.c) & [io.h](file:///e:/kernel-shell/kernel/arch/x86_64/io.h):** Native `inb`/`outb`/`inw`/`outw` hardware I/O driving COM1 UART (`0x3F8`) and VGA text memory (`0xB8000`).
* **[kernel/core/kmain.c](file:///e:/kernel-shell/kernel/core/kmain.c):** Kernel orchestrator booting all hardware, memory, syscall, process, and disk subsystems in dependency order and spawning PID 1.

### B. The 4 Approved Core Kernel Engines (`E1`–`E4`)
* **Engine E1 — Process Management (`Bhavana B`):**
  * Files: [process.h](file:///e:/kernel-shell/kernel/process/process.h), [process.c](file:///e:/kernel-shell/kernel/process/process.c), [context_switch.asm](file:///e:/kernel-shell/kernel/process/context_switch.asm), [elf_loader.c](file:///e:/kernel-shell/kernel/exec/elf_loader.c)
  * Concepts: Fixed 64-slot PCB (`process_t`), 6 states (`UNUSED`, `EMBRYO`, `READY`, `RUNNING`, `BLOCKED`, `TERMINATED`), `PID 0` idle + `PID 1` shell, ELF64 disk loading, **3 runtime-switchable schedulers** (`Round Robin` `50 ms`, `Priority Preemptive` `1–10`, `FCFS`), `fork`/`exec`/`spawn`/`kill`/`reap`/`yield`, hardware Ring 0 $\rightarrow$ Ring 3 drop via `iretq`.
* **Engine E2 — Memory Management (`Pradeep B`):**
  * Files: [pmm.c](file:///e:/kernel-shell/kernel/memory/pmm.c), [vmm.c](file:///e:/kernel-shell/kernel/memory/vmm.c), [heap.c](file:///e:/kernel-shell/kernel/memory/heap.c)
  * Concepts:
    * **PMM:** 4-KiB frame allocator using a `uint64_t` bitmap (`O(N/64)` scan with `__builtin_ctzll`), tracking ~511 MiB (`131,040` frames) with alignment, out-of-bounds, and double-free rejection.
    * **VMM:** Hardware 4-level x86-64 radix tree (`PML4` $\rightarrow$ `PDPT` $\rightarrow$ `PD` $\rightarrow$ `PT`, 512 entries/level) + `invlpg` TLB flush + `PAGE_USER` hardware protection.
    * **Heap:** 16 MiB dynamic allocator (`kmalloc`/`kfree`) using First-Fit search and doubly-linked **Boundary Tags** (`0xDEADBEEF` alloc / `0xFEEDFACE` free / `0xCAFEBABE` footer) for $O(1)$ coalescing and double-free protection.
* **Engine E3 — File Management (`Vikitha R`):**
  * Files: [fs.h](file:///e:/kernel-shell/kernel/fs/fs.h), [fs.c](file:///e:/kernel-shell/kernel/fs/fs.c), [ata.h](file:///e:/kernel-shell/kernel/drivers/ata.h), [ata.c](file:///e:/kernel-shell/kernel/drivers/ata.c)
  * Concepts: Direct IDE PIO storage driver (`0x1F0–0x1F7` LBA28) + persistent **MiniFS v2** (`0x4D494E32`, `1024 B` blocks from `LBA 2048`, `16,384` blocks, `256` 64-byte inodes, `direct[8]` + single `indirect` (`256`) + `double_indirect` (`65,536` ptrs, ~64.25 MiB max file), `32 B` `fs_dirent_t`, `MAX_OPEN_FILES = 32` FDs).
* **Engine E4 — Kernel Observability & Performance (`Zakiya T`):**
  * Files: [syscall.h](file:///e:/kernel-shell/kernel/syscall/syscall.h), [syscall.c](file:///e:/kernel-shell/kernel/syscall/syscall.c), [ata.c](file:///e:/kernel-shell/kernel/drivers/ata.c)
  * Concepts: `SYS_OBSERVE` 5-stage Ring 3 $\rightarrow$ `int 0x80` $\rightarrow$ Kernel Subsystems $\rightarrow$ `iretq` $\rightarrow$ Shell live trace cards, `rdtsc()` hardware cycle counters, `ata_snapshot_telemetry()`, `fs_list_telemetry_t`, scheduler decision/switch metrics.

### C. Shared ABI Contract & Supporting Ring 3 Shell (`myshell-indp`)
* **Shared ABI Contract:** [include/syscall_nums.h](file:///e:/kernel-shell/include/syscall_nums.h) $\leftrightarrow$ [myshell-indp/libc/include/syscall.h](file:///e:/kernel-shell/myshell-indp/libc/include/syscall.h) (31 syscall IDs `SYS_EXIT=1`..`SYS_SHUTDOWN=31` + shared `user_mem_stats_t`, `user_proc_info_t`, `user_fs_stat_t`).
* **Freestanding `libc` (`myshell-indp/libc/src/`):** [`crt0.asm`](file:///e:/kernel-shell/myshell-indp/libc/src/crt0.asm) starts `_start` and calls `main()`; [`syscall.c`](file:///e:/kernel-shell/myshell-indp/libc/src/syscall.c) triggers `int $0x80`; [`stdio.c`](file:///e:/kernel-shell/myshell-indp/libc/src/stdio.c), [`unistd.c`](file:///e:/kernel-shell/myshell-indp/libc/src/unistd.c), [`dirent.c`](file:///e:/kernel-shell/myshell-indp/libc/src/dirent.c), [`stat.c`](file:///e:/kernel-shell/myshell-indp/libc/src/stat.c) wrap POSIX calls (`open`, `read`, `write`, `fork`, `execvp`, `waitpid`, `readdir`, `stat`) directly to `int $0x80`.
* **Shell Frontend (`myshell-indp/src/`):** REPL in [`main.c`](file:///e:/kernel-shell/myshell-indp/src/main.c) $\rightarrow$ [`lexer.c`](file:///e:/kernel-shell/myshell-indp/src/lexer.c) $\rightarrow$ [`parser.c`](file:///e:/kernel-shell/myshell-indp/src/parser.c) $\rightarrow$ [`executor.c`](file:///e:/kernel-shell/myshell-indp/src/executor.c) $\rightarrow$ builtins (`ls`, `cat`, `mkdir`, `touch`, `write`, `nano`, `ps`, `top`, `mem`, `memtest`, `sched`, `sysinfo`, `lscpu`, `whoami`, `diskinfo`, `spawn`, `kill`, `reap`, `yield`, `observe`, `exit`).

---

## 4. End-to-End Demo Execution Flow (What Happens Live on Screen)

1. **Boot (`make qemu`):** GRUB (`minikernel.iso`) loads `bin/kernel.bin` at `0x100000` $\rightarrow$ `boot.asm` enters 64-bit Long Mode $\rightarrow$ `kmain()` initializes GDT, IDT, PIC, 100 Hz PIT, 511 MiB PMM, PML4 VMM, 16 MiB Heap, `int 0x80`, and ATA PIO `disk.img`.
2. **Disk Load & Ring 3 Drop:** `kmain()` reads `/bin/myshell` from MiniFS via ATA port `0x1F0`, maps its ELF64 segments at `0x01000000`, sets `TSS.RSP0`, and runs `iretq` to drop into Ring 3 (`_start` $\rightarrow$ `main()`).
3. **Interactive Demo Commands:**
   * `whoami` & `lscpu`: Reads live hardware `CS` (`0x0023` = Ring 3) and executes `cpuid`.
   * `sysinfo`, `ps`, `top -n 1`, `mem`, `diskinfo`: Invoke `int $0x80` (`SYS_PROC_LIST`, `SYS_MEM_STATS`, `SYS_DISK_INFO`, `SYS_SCHED_GET`) into `E1`–`E3`.
   * `sched` / `sched quantum 10` / `sched priority` / `sched rr 5`: Reconfigures kernel scheduler live (`SYS_SCHED_SET`).
   * `observe on` + `ls` / `mem` / `touch`: Prints live 5-stage kernel trace cards showing `Ring 3 -> int 0x80 -> Inode/ATA 0x1F0/PMM -> iretq -> Ring 3`.
   * `memtest`: Runs PMM + Heap allocation, write/read verify, free conservation check, and deliberate double-free guard check inside Ring 0.
   * `ls`, `cat`, `mkdir`, `write`, `nano`: Persist real files/directories on `disk.img` across reboots.
   * `exit`: Invokes `SYS_SHUTDOWN`, flushes ATA disk cache (`0xE7`), and cleanly powers off QEMU via ACPI (`0x604`).

---

## 5. Planned vs. Implemented vs. Current Stage

* **Planned (S0 & S1):** Real bootable x86-64 MiniKernel with 4 modular engines (`E1` Process, `E2` Memory, `E3` MiniFS/ATA, `E4` Observability & Performance), supporting Ring 3 shell (`myshell`), `FR-01`–`FR-12`, and `NFR-01`–`NFR-08`.
* **Implemented & Verified Right Now (Stage S2 Active Implementation):**
  * Real x86-64 Long Mode kernel, GDT/IDT/PIC/PIT, full PMM + 4-level PML4 VMM + 16 MiB Heap (`memtest` passes), persistent MiniFS v2 on ATA `disk.img`, independent Ring 3 ELF64 shell (`myshell.elf`), 31 syscalls (`int 0x80`), multi-policy scheduler (`RR`/`Priority`/`FCFS`), live `observe on` trace cards, host-independent `sysinfo`/`top`/`lscpu`, and automated QEMU verification (`scripts/test_model2.py` passing 100%).
* **Remaining Integration Polish (Pre-Final Gate):**
  1. Switch `CR3` (`vmm_switch_address_space(current_proc->pml4)`) inside `scheduler_tick()` and `process_yield()` for full per-process address space swaps on context switches.
  2. Track `owner_pid` in `file_descriptor_t` (`FR-06`) so file descriptors are strictly bound/cleaned up per process.
  3. Add shell `learn` Mode (`FR-11`) and `verify` command (`FR-12`) inside `myshell-indp`.
  4. Print the already-captured `rdtsc()` elapsed cycles and ATA sector deltas (currently `(void)`-ed inside `print_observer_lifecycle()` in `kernel/syscall/syscall.c`), plus keep an inspectable `E4` event ring buffer (`FR-08`).
