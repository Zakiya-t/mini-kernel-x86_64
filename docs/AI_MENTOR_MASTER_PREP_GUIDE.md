# AI Mentor Test Master Preparation Guide (90 Marks — S0, S1, S2)
**Project:** `mini-kernel-x86_64` — Pure 64-bit Bootable Mini Kernel with Process, Memory, File Management & Live Observability  
**Theme:** System Software and Development Tools  
**Team 14 Engines:** `E1` Process Management (Bhavana B) | `E2` Memory Management (Pradeep B) | `E3` File Management / MiniFS (Vikitha R) | `E4` Kernel Observability & Performance (Zakiya T)

---

## 0. How to Score 1/1 on Every Descriptive Question (Grading Formula)

AI Mentor grades **conceptual correctness** per question (`1 mark each`). Weak students write vague textbook lines (*"We use scheduling to manage processes"* $\rightarrow$ 0.5 marks). To guarantee **full 1.0 mark** on every descriptive question, always include **all 3 elements** in 2–4 crisp sentences:
1. **Exact CS/System Concept** (e.g., *preemptive time-slicing via hardware timer IRQ, 4-level radix page table, Ring 0/3 hardware privilege separation*).
2. **Exact Project Implementation Detail** (e.g., *`8254 PIT` at `100 Hz` ticks every `10 ms` triggering `scheduler_tick()`, `int 0x80` IDT gate vector `128`, `0x4D494E32` MiniFS superblock*).
3. **Why / Failure Behavior** (e.g., *prevents starvation and isolates Ring 3 faults via `#PF`/`#GP` exception confinement without crashing the kernel*).

---

## 1. Master Numbers & Architecture Cheat Sheet (Memorize These)

| Subsystem / Engine | Exact Key Facts in Our Codebase |
| :--- | :--- |
| **Boot & Hardware Foundation** | Multiboot (`0x1BADB002` / `0x2BADB002`) $\rightarrow$ `boot.asm` switches 32-bit Protected Mode to 64-bit Long Mode (`CR4.PAE`, `EFER.LME`, `CR0.PG`) $\rightarrow$ `kmain()` @ `0x100000` (1 MiB). GDT (`0x08` Kernel CS, `0x10` Kernel DS, `0x1B` User DS, `0x23` User CS + TSS `RSP0`), IDT (256 gates: `0–31` exceptions, `32–47` IRQs, `128 / 0x80` syscall gate `DPL=3`), 8259 PIC (`0x20`/`0xA0`), 8254 PIT (`100 Hz` = `10 ms` tick), COM1 Serial (`0x3F8`), VGA (`0xB8000`). |
| **E1: Process Management** | `MAX_PROCESSES = 64` fixed PCB array (`process_t`). States: `UNUSED(0)`, `EMBRYO(1)`, `READY(2)`, `RUNNING(3)`, `BLOCKED(4)`, `TERMINATED(5)`. `PID 0` = `kernel_idle` (Ring 0), `PID 1` = `/bin/myshell` (Ring 3). Policies: **Round Robin** (`DEFAULT_QUANTUM = 5` ticks = `50 ms`), **Priority Preemptive** (`1`–`10`), **FCFS**. Context switch via `interrupt_frame_t` + `TSS.RSP0` + `iretq`. |
| **E2: Memory Management** | **PMM**: 4-KiB (`4096 B`) physical frame bitmap (`uint64_t *pmm_bitmap`, `~511 MiB` / `131,040` frames, $O(N/64)$ word scan via `__builtin_ctzll`, double-free & alignment check). **VMM**: 4-level paging (`PML4 -> PDPT -> PD -> PT`, 512 8-byte entries per 4-KiB table, 9-bit indices, `invlpg`, `CR3`). **Heap**: `16 MiB` first-fit doubly linked list with magic boundary tags (`0xDEADBEEF` alloc, `0xFEEDFACE` free, `0xCAFEBABE` footer), $O(1)$ coalescing, double-free detection. |
| **E3: File Management (MiniFS)** | Virtual 1 GiB ATA disk (`disk.img`), Primary IDE PIO ports `0x1F0–0x1F7` (`LBA28`). **MiniFS v2**: `FS_MAGIC = 0x4D494E32` (`"MIN2"`), starts at `LBA 2048` (1 MiB offset), `1024 B` block size (`2` ATA sectors), `16,384` blocks (`16 MiB`), `256` inodes (`64 B` each, 16/block). Addressing: `direct[8]` + single `indirect` (`256` ptrs) + `double_indirect` (`65,536` ptrs, max ~64.25 MiB). `fs_dirent_t` = `32 B` (`name[27]`). `MAX_OPEN_FILES = 32`. |
| **E4: Observability & Perf** | Live syscall observer (`observe on` / `SYS_OBSERVE`), 5-stage Ring 3 $\rightarrow$ Ring 0 $\rightarrow$ ATA/PMM $\rightarrow$ `iretq` lifecycle cards, hardware `rdtsc()` cycle timing, `ata_snapshot_telemetry()` sector read/write deltas, `fs_list_telemetry_t`, `stat_context_switches`, `stat_decisions`. |
| **Supporting Shell & ABI** | Independent `ELF64` binary (`myshell.elf`), entry `0x01000000`, compiled with `-ffreestanding -nostdinc -nostdlib -mno-red-zone -no-pie`. Zero dynamic libs (`readelf -d`), zero Linux `syscall` opcodes. Uses **`int $0x80`** (`cd 80`) with **31 custom syscalls** (`SYS_EXIT=1` to `SYS_SHUTDOWN=31`). Stored inside `disk.img` (`/bin/myshell`). |

---

## 2. Stage-by-Stage Focus (S0 vs. S1 vs. S2)

* **Stage 0 (S0 — Problem Definition & Stakeholders):** Why real bootable OS beats high-level Python/Java simulations; stakeholders (OS learners, faculty/evaluators); pain points (textbook OS concepts are abstract, production kernels are risky/hard to inspect); project scope & boundaries (x86-64 QEMU target, not a production Linux/SQL DBMS).
* **Stage 1 (S1 — Functional Requirements & Engine Decomposition):** `FR-01`–`FR-12`, `NFR-01`–`NFR-08`, `UC-01`–`UC-12`, RTM traceability, strict decomposition into **4 Engines (`E1`–`E4`)** with non-overlapping boundaries and KPIs (`myshell` is a supporting module, NOT a 5th engine). Also honest verification awareness (e.g., proving non-zero context switches, validating `memtest`, distinguishing implemented vs. in-progress integration targets like per-PID FD ownership `FR-06` and shell `learn`/`verify` `FR-11`/`FR-12`).
* **Stage 2 (S2 — Architecture, Data, Algorithms & Security Design):** 4-tier architecture (User Shell $\rightarrow$ Trap Gate `0x80` $\rightarrow$ Core Engines `E1`–`E4` $\rightarrow$ Hardware/ATA); inter-engine interfaces; ER schema (PCB, PML4, Heap tags, Superblock/Inode/Dirent/FD); complexity & suitability of chosen algorithms; defense-in-depth (`Ring 0/3`, `PAGE_USER`, canonical bounds `< 0x0000800000000000`, exception confinement, automated testing via `scripts/test_model2.py`).

---

## 3. PERSONA 1: SYSTEMS THINKING
*Focus: End-to-end workflows, inter-engine interactions (`E1`–`E4`), dependency ordering, failure scenarios, and blast-radius containment.*

### Systems Thinking — Practice MCQs (10 High-Probability Questions)

**Q1 (S0):** Why does this project run an x86-64 kernel in QEMU rather than building an OS scheduler simulator in Python?  
A) Python cannot implement Round Robin queues  
B) High-level simulations cannot execute real hardware CPU rings, MMU paging (`CR3`), interrupt gates (`int 0x80`), or ATA I/O ports  
C) QEMU avoids needing a compiler  
D) Python runs only in Ring 0  
**Answer: B**

**Q2 (S1):** According to the S1 Engine Decomposition Rule (`NFR-05`), why is `myshell-indp` classified as a *Supporting Module* rather than a 5th approved engine (`E5`)?  
A) It cannot compile into ELF64  
B) Frontend/UI shells dispatch user requests across kernel boundaries rather than owning distinct internal Ring 0 kernel state (`PCB`, `PMM`, `MiniFS`, `Telemetry`)  
C) Shells run in Ring 0  
D) It uses Windows APIs  
**Answer: B**

**Q3 (S1/S2):** During `elf_load("/bin/myshell")` inside `kmain()`, which exact engine interaction sequence occurs?  
A) `E4 -> E2 -> E1`  
B) `E1` asks `E3` (`MiniFS` + `ATA`) to read ELF bytes from disk, and asks `E2` (`PMM` + `VMM`) to allocate physical frames and map user virtual pages  
C) `E3` directly schedules processes  
D) `E2` formats `disk.img`  
**Answer: B**

**Q4 (S2):** What happens when `ps` executes inside `myshell.elf`?  
A) It reads Ubuntu's `/proc` directory  
B) It triggers `SYS_PROC_LIST (11)` via `int 0x80` (`Ring 3 -> Ring 0`), `E1` copies active entries from `process_table[64]` after validating the user buffer `< 0x0000800000000000`, and `iretq` returns to Ring 3  
C) `E2` queries `CR3` directly in Ring 3  
D) `E3` lists inodes  
**Answer: B**

**Q5 (S2 — Failure Scenario):** What happens if a buggy Ring 3 user process triggers a Page Fault (`#PF`, Vector 14) or General Protection Fault (`#GP`, Vector 13)?  
A) The entire MiniKernel panics and hangs in an infinite loop  
B) Windows catches the exception  
C) `isr_dispatch()` checks `(frame->cs & 3) != 0`, logs the fault diagnostics, terminates **only** the offending user process via `process_exit()`, and recovers cleanly back to PID 1 (`myshell`)  
D) It switches to FCFS  
**Answer: C**

**Q6 (S1 — Boot Dependency):** Why must `pmm_init()`, `vmm_init()`, and `heap_init()` execute **before** `fs_init()` and `process_create()` in `kmain.c`?  
A) Filesystem doesn't use memory  
B) Process stacks, page tables (`VMM`), and dynamic filesystem/ELF buffers depend on `E2` (`PMM`/`Heap`) already being active  
C) `pit_init()` requires MiniFS first  
D) GRUB loads `heap.c` separately  
**Answer: B**

**Q7 (S2 — Boundary Validation Failure):** What does `syscall_dispatcher()` do if a Ring 3 program passes a kernel address (`0xFFFF800000100000` or `>= 0x0000800000000000`) to `SYS_PROC_LIST` or `SYS_FS_LIST`?  
A) Copies kernel memory into it  
B) Rejects the syscall immediately with `-14` (`-EFAULT`) without writing to that pointer  
C) Reboots QEMU  
D) Disables interrupts  
**Answer: B**

**Q8 (S1/S2 — Resource Exhaustion):** What happens in `E2` if a user calls `kfree()` twice on the same heap pointer (`SYS_MEM_FREE` / `memtest`)?  
A) Corrupts the doubly linked free list silently  
B) Triggers a triple fault  
C) `kfree()` validates header/footer magic tags (`0xDEADBEEF`/`0xFEEDFACE`), logs a `DOUBLE FREE` warning, and aborts without altering valid heap state (`NFR-01`)  
D) Frees all process PCBs  
**Answer: C**

**Q9 (S2):** Why must `TSS.RSP0` be updated whenever `scheduler_tick()` (`E1`) switches `current_proc` to another process?  
A) To change ATA disk sectors  
B) Because when a Ring 3 process later triggers `int 0x80` or an IRQ, the x86-64 CPU automatically loads `TSS.RSP0` as the destination Ring 0 kernel stack pointer  
C) To reset the PIT frequency  
D) To flush `disk.img`  
**Answer: B**

**Q10 (S2):** When a command runs with `observe on`, how does `E4` interact with `E1`/`E2`/`E3` without corrupting their functional behavior (`NFR-04`, `NFR-05`)?  
A) It rewrites their private structs  
B) It reads `rdtsc()` and snapshots ATA/scheduler counters before and after `syscall_dispatcher()` dispatches to the engine, emitting read-only telemetry without mutating subsystem logic  
C) It stops all interrupts permanently  
D) It pauses MiniFS writes  
**Answer: B**

### Systems Thinking — Descriptive Q&A (Model 1-Mark Answers)

1. **(S0) Explain the core problem your MiniKernel solves compared to OS simulation programs, and identify the primary failure mode of simulations.**  
   *Model Answer:* High-level OS simulations in Python or Java only model abstract queues without real privilege rings, hardware interrupts, MMU paging, or disk I/O. Our MiniKernel solves this by booting real x86-64 machine code (`kernel.bin`) in QEMU, enforcing genuine Ring 0/Ring 3 hardware isolation, `int 0x80` traps, 4-level paging, and ATA PIO MiniFS storage so learners observe authentic hardware-level OS behavior.

2. **(S1) Trace the end-to-end dependency chain when `E1` creates and runs a user program from disk (`spawn` or boot PID 1). Which engines fail if `E3` returns an error?**  
   *Model Answer:* `E1` allocates a `process_t` PCB slot, calls `E3` (`elf_load` via `MiniFS` + `ATA PIO`) to read the ELF64 binary headers and segments from `disk.img`, and calls `E2` (`pmm_alloc_frame` / `vmm_map_page`) to map code/stack pages into the process's `PML4`. If `E3` fails (missing file or I/O error), `elf_load` returns an error code and `E1` marks the PCB slot `PROC_UNUSED` without entering Ring 3.

3. **(S2) Describe the complete workflow from typing `ls` in `myshell` to output appearing in the terminal, noting ring transitions and engines involved.**  
   *Model Answer:* The Ring 3 shell (`myshell`) invokes `sys_call(SYS_FS_LIST, ...)` using `int 0x80`, trapping via IDT Vector 128 (`TSS.RSP0`) into Ring 0. `syscall_dispatcher()` checks pointer bounds (`< 0x0000800000000000`) and dispatches to `E3` (`fs_list`), which resolves directory inode `#1`, reads data blocks over ATA port `0x1F0`, and copies `fs_user_dirent_t` entries back to Ring 3; `E4` captures `rdtsc`/ATA deltas, `iretq` returns to Ring 3, and `printf` invokes `SYS_WRITE` to push characters to UART `0x3F8` and VGA `0xB8000`.

4. **(S2) Explain your failure-isolation strategy when invalid inputs or hardware faults occur in user space (`NFR-01`, `NFR-02`).**  
   *Model Answer:* First, `syscall_dispatcher()` rejects invalid syscall IDs (`-ENOSYS`), null/out-of-range user pointers or overflowing buffer lengths (`-EFAULT`), and invalid PIDs/FDs before mutating kernel state. Second, `E2` detects OOM and double-free attempts via bitmap/magic-tag checks (`0xDEADBEEF`), while `isr_dispatch()` inspects `frame->cs & 3` so CPU faults (`#PF`/`#GP`) in Ring 3 terminate only the faulty user process cleanly instead of halting the kernel.

5. **(S1) What happens if two subsystems have tight coupling vs. your strict engine boundaries (`NFR-05`), and what integration gap did your team identify for per-process file descriptors (`FR-06`)?**  
   *Model Answer:* Enforcing modular engine APIs ensures `E1` calls `E2`/`E3` interfaces instead of mutating `pmm_bitmap` or raw disk sectors directly, making debugging and ownership independent. In our audit, while `E3` tracks open files via `fd_table[32]`, associating each `file_descriptor_t` with `owner_pid` (`FR-06`) and switching `CR3` (`vmm_switch_address_space`) inside `scheduler_tick()` remain key integration refinements for full per-process resource isolation.

---

## 4. PERSONA 2: CORE CS KNOWLEDGE
*Focus: OS/OSPP, COA (x86-64 hardware), DSA/DAA data structures & time complexities, and storage/metadata schemas applied to our project.*

### Core CS Knowledge — Practice MCQs (10 High-Probability Questions)

**Q1 (COA — Paging):** In our x86-64 VMM (`kernel/memory/vmm.h`), how many index bits does each of the 4 page table levels (`PML4`, `PDPT`, `PD`, `PT`) use, and how many entries are in each 4-KiB table?  
A) 10 bits, 1024 entries  
B) 9 bits (`0x1FF` mask), 512 entries of 8 bytes each  
C) 12 bits, 4096 entries  
D) 8 bits, 256 entries  
**Answer: B**

**Q2 (OS — Privilege Rings):** Which CPU instruction saves `SS, RSP, RFLAGS, CS, RIP` to drop privilege from Ring 0 Kernel Mode (`CS=0x08`) into Ring 3 User Mode (`CS=0x23`)?  
A) `jmp`  
B) `call`  
C) `iretq`  
D) `hlt`  
**Answer: C**

**Q3 (DSA/DAA — Physical Memory Allocator):** What is the time complexity of finding a free 4-KiB frame in our PMM (`pmm_alloc_frame()` using a `uint64_t` bitmap + `__builtin_ctzll`)?  
A) $O(N \log N)$  
B) $O(N/64)$ word scan with $O(1)$ bit-position detection inside the first non-full 64-bit word  
C) $O(N^2)$  
D) $O(2^N)$  
**Answer: B**

**Q4 (DSA — Dynamic Heap):** Why does `heap.c` place **both** a `heap_block_t` header (`0xDEADBEEF`/`0xFEEDFACE`) and a `heap_footer_t` (`0xCAFEBABE`) around each chunk?  
A) To encrypt strings  
B) To enable **$O(1)$ bidirectional coalescing** with the previous/next neighbor on `kfree()` and detect heap corruption or double-free bugs  
C) For network packet routing  
D) For GRUB multiboot checksums  
**Answer: B**

**Q5 (Storage/OS — MiniFS Inode Addressing):** Given `FS_BLOCK_SIZE = 1024 B`, `direct[8]`, 1 single-indirect block (`256` 4-byte pointers), and 1 double-indirect block (`256 * 256` pointers), what is the lookup cost for the first 8 KiB of a file vs. maximum file size?  
A) $O(N)$ lookup, max 8 KiB  
B) $O(1)$ direct index lookup for `<= 8 KiB`, scalable up to ~64.25 MiB (`65,800` blocks) via indirect blocks  
C) Binary search tree, 1 GiB max  
D) Hash table, 4 KiB max  
**Answer: B**

**Q6 (OS — Scheduling Algorithms):** Which statement accurately compares the 3 scheduling policies implemented in `kernel/process/process.c`?  
A) FCFS preempts every 10 ms; RR never preempts  
B) **RR** preempts via PIT (`100 Hz`) when `time_slice == 0` (starvation-free); **Priority Preemptive** picks max `priority` (`1..10`) across `READY`/`RUNNING` PCBs; **FCFS** runs non-preemptively until yield/exit  
C) All 3 use multi-level feedback queues  
D) Priority ignores `READY` state  
**Answer: B**

**Q7 (COA — Hardware I/O):** How does `kernel/drivers/ata.c` communicate with the virtual hard disk, as opposed to normal RAM access?  
A) Through POSIX `fopen()`  
B) Port-mapped I/O (`inb`/`outb` / `inw`/`outw`) over ATA controller ports `0x1F0–0x1F7` and `0x3F6` in LBA28 PIO mode  
C) USB DMA over HTTP  
D) BIOS `int 0x13` in Long Mode  
**Answer: B**

**Q8 (OS — Context Switch):** During `scheduler_tick()` (`IRQ0`), why must the kernel save general-purpose registers (`interrupt_frame_t`) as well as updating `TSS.RSP0`?  
A) Because C compilers clear registers automatically  
B) So the interrupted process resumes from the exact instruction (`RIP`), stack (`RSP`), and CPU state (`RAX..R15`, `RFLAGS`) on its next turn without corrupting registers  
C) To format the ATA disk  
D) To compute Multiboot checksums  
**Answer: B**

**Q9 (COA — Timer & PIC):** Why does `pic_init()` remap the 8259 PIC IRQ0–IRQ15 from CPU vectors `0x08–0x0F` to `0x20–0x2F` (`32–47`)?  
A) To make the CPU run faster  
B) Because x86 CPU hardware exceptions (`#DF`, `#GP`, `#PF`, etc.) occupy vectors `0–31`, so remapping avoids IRQ collisions with CPU faults  
C) Because GRUB demands IRQ0 at `0x80`  
D) To disable keyboard input  
**Answer: B**

**Q10 (OS — TLB Coherency):** After `vmm_map_page()` updates a page table entry in `E2`, why does it immediately call `invlpg(virt)`?  
A) To clear the ATA disk cache  
B) To invalidate the stale virtual-to-physical translation cached in the CPU's Translation Lookaside Buffer (TLB)  
C) To switch from Ring 3 to Ring 0  
D) To reset the PIT counter  
**Answer: B**

### Core CS Knowledge — Descriptive Q&A (Model 1-Mark Answers)

1. **(COA/OS) Why are 4-level page tables (`PML4` $\rightarrow$ `PDPT` $\rightarrow$ `PD` $\rightarrow$ `PT`) used in x86-64 instead of a single flat page table array?**  
   *Model Answer:* A 64-bit virtual address space with 4-KiB pages would require millions of entries in a flat array, wasting gigabytes of RAM. Our hierarchical 4-level radix tree in `vmm.c` (using 9 bits per level = 512 entries per 4-KiB table) allocates lower-level page tables on demand only for mapped virtual regions, keeping memory overhead compact while supporting per-process address spaces and `PAGE_USER` hardware protection.

2. **(OS) Contrast Round Robin, Priority Preemptive, and FCFS scheduling in `E1` in terms of preemption, starvation risk, and turnaround/responsiveness.**  
   *Model Answer:* Round Robin (`time_slice = 5` ticks = `50 ms` at `100 Hz`) rotates through the 64-slot PCB table in $O(N)$, guaranteeing zero starvation and high interactive responsiveness. Priority Preemptive selects the highest `priority` (`1`–`10`) `READY` task on quantum expiry (fast response for high-priority tasks, risk of starvation for low-priority ones), whereas FCFS runs non-preemptively until yield/completion (zero preemption overhead, high convoy effect).

3. **(DSA) Justify the choice of data structures across `E2` (PMM + Heap) and `E1` (PCB table) in a kernel without unlimited dynamic memory.**  
   *Model Answer:* `E1` uses a fixed 64-element `process_t[]` array so PID lookup is $O(1)$ and scheduler ticks inside interrupt context never risk heap allocation failure. `E2` uses a bit-packed `uint64_t` bitmap for PMM ($O(N/64)$ word scan via `__builtin_ctzll`) for minimal metadata footprint, and a first-fit doubly linked heap with magic headers/footers (`0xDEADBEEF`/`0xCAFEBABE`) for $O(1)$ bidirectional coalescing and double-free verification.

4. **(Storage/DBMS concepts) How does MiniFS (`E3`) achieve both fast small-file lookup and large-file scalability up to ~64 MiB?**  
   *Model Answer:* Each 64-byte `fs_inode_t` stores 8 direct 1024-byte block pointers (`direct[8]`), giving immediate $O(1)$ access for files up to 8 KiB. For larger files, the inode chains a single indirect block (`256` block pointers = 256 KiB) and a double indirect block (`256 × 256 = 65,536` pointers), scaling storage cleanly up to ~64.25 MiB while tracking free blocks/inodes persistently in disk bitmaps behind superblock `0x4D494E32`.

5. **(COA) What role does the IDT (`int 0x80`) and `TSS.RSP0` play when crossing between Ring 3 and Ring 0?**  
   *Model Answer:* Because Ring 3 user programs cannot execute privileged hardware instructions or access supervisor memory directly, `sys_call()` triggers `int 0x80` referencing IDT slot 128 (`0xEE`, `DPL=3`). Hardware atomically switches from the untrusted user stack to the trusted kernel stack pointer stored in `TSS.RSP0`, pushes the user `SS/RSP/RFLAGS/CS/RIP` frame, enters Ring 0 (`CS=0x08`), and returns safely via `iretq`.

---

## 5. PERSONA 3: THEME KNOWLEDGE (*System Software and Development Tools*)
*Focus: Toolchains, cross/freestanding compilation, linker scripts (`linker.ld`), Multiboot/GRUB, ELF64 format, kernel vs. user ABI separation, QEMU vs. KVM, and observability/test tooling.*

### Theme Knowledge — Practice MCQs (10 High-Probability Questions)

**Q1 (Toolchain Flags):** Why are both `kernel.bin` and `myshell.elf` compiled with `-ffreestanding -fno-builtin -nostdlib -nostdinc`?  
A) To speed up graphics rendering  
B) To forbid linking host OS libraries (`glibc`, `kernel32.dll`) or calling Linux/Windows syscalls—forcing binaries to use only our custom kernel code and freestanding `libc`  
C) To convert C into Python  
D) To enable KVM acceleration  
**Answer: B**

**Q2 (ABI Flag):** Why is **`-mno-red-zone`** strictly mandatory when compiling x86-64 kernel code in GCC?  
A) It disables VGA colors  
B) System V AMD64 ABI reserves a 128-byte "red zone" below `RSP`; CPU hardware interrupts (`IRQ0`, `#PF`) push interrupt frames onto the active stack and would silently corrupt red-zone local variables if enabled  
C) It shrinks `.iso` file size  
D) It enables SSE2 floats  
**Answer: B**

**Q3 (Linker Scripts):** In our root `linker.ld`, why is the `.multiboot` section placed first at `1M` (`0x100000`) with `KEEP(*(.multiboot))`?  
A) So `myshell.elf` loads first  
B) The Multiboot specification requires the `0x1BADB002` header to appear within the first **8 KiB** of the kernel image so GRUB can identify and load `kernel.bin`  
C) To protect VGA memory  
D) To compress `.bss`  
**Answer: B**

**Q4 (ELF64 Proof):** How can you forensically prove using standard binutils (`readelf`, `objdump`) that `myshell.elf` executes independently of the Ubuntu/Windows host OS?  
A) Check file size  
B) `readelf -d myshell.elf` reports *"no dynamic section"* (no `libc.so` / `.dll`), and `objdump -d` shows `cd 80` (`int $0x80`) in `<sys_call>` with **0** `syscall` instructions  
C) Rename it to `.exe`  
D) Run `ls` in Ubuntu  
**Answer: B**

**Q5 (Binary Separation):** How are the compiled outputs `bin/kernel.bin`, `bin/minikernel.iso`, `myshell.elf`, and `disk.img` related at runtime?  
A) `kernel.bin` and `myshell.elf` are linked into one binary  
B) `kernel.bin` (Ring 0) is packaged with GRUB inside `minikernel.iso` to boot the machine; `myshell.elf` (Ring 3, linked separately at `0x01000000`) is written onto `disk.img` (`/bin/myshell`) and dynamically loaded by `elf_loader.c`  
C) Only `.o` files run in QEMU  
D) `disk.img` boots GRUB  
**Answer: B**

**Q6 (Virtualization vs. Emulation):** When running `make qemu` on Windows/WSL2 without `/dev/kvm`, how does QEMU execute our kernel?  
A) It runs a Java simulation of C functions  
B) QEMU uses **TCG (Tiny Code Generator)** software CPU & hardware emulation to execute real compiled x86-64 machine instructions; KVM is only a hardware acceleration optimization, not a requirement  
C) WSL Ubuntu runs `kmain()` natively as a Linux process  
D) Windows Hyper-V rewrites C code  
**Answer: B**

**Q7 (Observability Tools):** How does our E4 system software measure syscall latency accurately at hardware resolution?  
A) Calls Linux `gettimeofday()`  
B) Reads the x86-64 CPU Time Stamp Counter via `rdtsc()` at entry and exit of `syscall_dispatcher()` and snapshots ATA driver read/write counters  
C) Uses `sleep(1)`  
D) Counts source code lines  
**Answer: B**

**Q8 (Build System Separation):** Why did we separate `myshell-indp`'s `.o` files into `myshell-indp/build/` rather than keeping them inside `src/`?  
A) Linker refuses `.o` files inside `src/`  
B) Clean build-artifact isolation (`S0/S2` software engineering hygiene): source trees stay clean of generated binaries while `Makefile` still links `myshell-indp/build/**/*.o` into `myshell.elf`  
C) It changes CPU privilege to Ring 0  
D) GRUB boots `build/*.o`  
**Answer: B**

**Q9 (System Software Tools):** What role does `scripts/install_shell.py` + `scripts/minifs_tool.py` play in the build toolchain?  
A) Compiles C to assembly  
B) Offline filesystem image builder: verifies/formats `disk.img` with MiniFS (`0x4D494E32`) on the host and writes `myshell.elf` into `/bin/myshell` so the booted kernel can load user ELF64 apps from virtual ATA storage  
C) Acts as QEMU's BIOS  
D) Replaces `ld`  
**Answer: B**

**Q10 (Testing & Diagnostics):** How does `scripts/test_model2.py` verify the entire kernel-shell system reproducibly (`NFR-06`)?  
A) Unit-tests C functions on Ubuntu Linux directly  
B) Launches real `qemu-system-x86_64` with `bin/minikernel.iso` and `disk.img`, drives interactive commands (`help`, `sysinfo`, `lscpu`, `ls`, `cat`, `ps`, `sched`, `memtest`, `exit`) over emulated COM1 serial (`-chardev stdio`), and verifies ACPI clean shutdown  
C) Runs static linting only  
D) Uses Windows PowerShell APIs  
**Answer: B**

### Theme Knowledge — Descriptive Q&A (Model 1-Mark Answers)

1. **(Toolchain) Explain why an operating system kernel and its Ring 3 user shell require separate linker scripts (`linker.ld`), freestanding compiler flags (`-ffreestanding`, `-nostdlib`, `-mno-red-zone`), and separate virtual entry addresses.**  
   *Model Answer:* Host C libraries (`glibc`) assume an underlying Linux/Windows kernel already exists, which isn't true when writing an OS. Compiling with `-ffreestanding -nostdlib -nostdinc` strips all host dependencies, `-mno-red-zone` prevents hardware interrupts from corrupting kernel stack locals, and separate `linker.ld` files place `kernel.bin` at `0x100000` (with `.multiboot` inside the first 8 KiB for GRUB) while linking `myshell.elf` independently at `0x01000000` so `elf_loader.c` loads it cleanly into Ring 3 user space.

2. **(Emulation vs Simulation) Explain the difference between Simulation, Emulation (QEMU TCG), Hardware Virtualization (KVM), and Bare-Metal execution in the context of this project.**  
   *Model Answer:* Simulation mocks OS concepts in high-level code without executing target CPU instructions; our project is **not** a simulation. It compiles native x86-64 machine code (`kernel.bin` + `myshell.elf`) booted via GRUB (`minikernel.iso`) capable of running on physical bare-metal hardware, while QEMU provides software hardware emulation (TCG) of CPU registers, 8254 PIT, 8259 PIC, and ATA ports (`0x1F0`) without requiring KVM hardware acceleration.

3. **(ABI & Host Independence) How do you verify that `myshell.elf` communicates through MiniKernel syscalls rather than calling host Linux or Windows syscalls?**  
   *Model Answer:* `readelf -d myshell.elf` confirms there is no dynamic section (no `libc.so` or Windows DLLs), and `objdump -d` verifies zero Linux `syscall` (`0f 05`) instructions while `<sys_call>` executes `int $0x80` (`cd 80`) with our custom syscall IDs (`SYS_MEM_STATS=8`, `SYS_PROC_LIST=11`, `SYS_FS_LIST=23`, `SYS_DISK_INFO=26`). At runtime, `observe on` prints the Ring 3 $\rightarrow$ IDT `0x80` $\rightarrow$ ATA PIO `0x1F0` / PMM lifecycle, and `mem`/`diskinfo` report QEMU's 511 MiB RAM and `QEMU HARDDISK` rather than host hardware.

4. **(System Tools) Explain how your build-and-install toolchain (`Makefile`, `grub-mkrescue`, `install_shell.py`, `test_model2.py`) bridges host development tools with target bare-metal execution.**  
   *Model Answer:* On the build host, `gcc` and `nasm` compile kernel objects into `build/` and shell objects into `myshell-indp/build/`, linking `bin/kernel.bin` and `myshell.elf` separately. `grub-mkrescue` packages `kernel.bin` into bootable `bin/minikernel.iso`, `install_shell.py` injects `myshell.elf` into the persistent MiniFS volume on `disk.img`, and `test_model2.py` automates live QEMU serial execution to validate every kernel subsystem end-to-end.

5. **(Observability Engineering) What makes kernel observability tools (`observe on`, `rdtsc`, `memtest`, `top`) essential in educational system software, and what overhead safeguards are used?**  
   *Model Answer:* Because kernel memory maps, scheduler ticks, and disk block I/O happen invisibly in Ring 0, learners cannot understand internal transitions without instrumentation. Our `E4` observability engine surfaces live 5-stage syscall lifecycle cards, hardware `rdtsc()` cycle latencies, ATA sector deltas, and safe `SYS_TEST_MEM` verification checks without altering underlying `E1`–`E3` state (`NFR-04`, `NFR-05`), and can be toggled cleanly (`observe on/off`) to eliminate I/O overhead during normal runs.
