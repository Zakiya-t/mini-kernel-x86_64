/* =============================================================================
 * elf_loader.c — ELF64 Executable Loader for x86-64 MiniKernel
 *
 * Loads ELF64 binaries directly from MiniFS into a fresh isolated per-process
 * address space (PML4) with strict user-space bounds and no static 4 MiB buffer.
 * ============================================================================= */

#include "exec/elf_loader.h"
#include "elf.h"
#include "fs/fs.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "process/process.h"
#include "core/kprintf.h"
#include "string.h"
#include "types.h"

static inline uint64_t page_align_up(uint64_t addr) {
    return (addr + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

static inline uint64_t page_align_down(uint64_t addr) {
    return addr & ~(PAGE_SIZE - 1);
}

const char *elf_error_string(int err) {
    switch (err) {
        case ELF_OK:            return "Success";
        case ELF_ERR_NOT_FOUND: return "File not found on MiniFS";
        case ELF_ERR_TOO_LARGE: return "ELF file exceeds maximum load size (4 MiB)";
        case ELF_ERR_BAD_MAGIC: return "Not an ELF file (bad magic bytes)";
        case ELF_ERR_NOT_64BIT: return "ELF is not 64-bit (ELFCLASS64 required)";
        case ELF_ERR_NOT_EXEC:  return "ELF is not an executable (ET_EXEC required)";
        case ELF_ERR_NOT_X86:   return "ELF is not x86-64 (EM_X86_64 required)";
        case ELF_ERR_NO_LOAD:   return "ELF has no PT_LOAD segments";
        case ELF_ERR_NO_MEM:    return "Physical memory allocation failed";
        case ELF_ERR_BAD_ADDR:  return "Segment virtual address is out of user space";
        case ELF_ERR_READ:      return "Disk read error while reading ELF segment";
        default:                return "Unknown ELF loader error";
    }
}

int elf_load(const char *path, process_t *proc, interrupt_frame_t *frame, int argc, const char *const argv[]) {
    if (!path || !proc || !frame) return ELF_ERR_NOT_FOUND;

    char kpath[128];
    strncpy(kpath, path, sizeof(kpath) - 1);
    kpath[sizeof(kpath) - 1] = '\0';

    /* 1. Verify file exists and size is within bounds */
    fs_stat_t st;
    if (fs_stat(kpath, &st) != 0) {
        KLOG_ERR("ELF Loader: File \"%s\" not found on MiniFS", kpath);
        return ELF_ERR_NOT_FOUND;
    }
    if (st.type != FS_TYPE_FILE) {
        KLOG_ERR("ELF Loader: \"%s\" is a directory, not an executable", kpath);
        return ELF_ERR_NOT_FOUND;
    }
    if (st.size > ELF_MAX_FILE_SIZE || st.size < sizeof(Elf64_Ehdr)) {
        KLOG_ERR("ELF Loader: \"%s\" invalid size (%u bytes)", kpath, st.size);
        return (st.size > ELF_MAX_FILE_SIZE) ? ELF_ERR_TOO_LARGE : ELF_ERR_BAD_MAGIC;
    }

    /* 2. Open ELF file */
    int fd = fs_open(kpath, O_RDONLY);
    if (fd < 0) {
        KLOG_ERR("ELF Loader: Failed to open \"%s\" (error %d)", kpath, fd);
        return ELF_ERR_NOT_FOUND;
    }

    /* 3. Read and validate ELF64 header */
    Elf64_Ehdr ehdr;
    if (fs_read(fd, &ehdr, sizeof(Elf64_Ehdr)) != (int)sizeof(Elf64_Ehdr)) {
        fs_close(fd);
        return ELF_ERR_READ;
    }

    int valid = elf64_check_valid(&ehdr);
    if (valid != 0) {
        fs_close(fd);
        return valid - 1;
    }

    if (ehdr.e_entry < USER_SPACE_MIN || ehdr.e_entry >= USER_SPACE_MAX) {
        fs_close(fd);
        return ELF_ERR_BAD_ADDR;
    }

    if (ehdr.e_phnum == 0 || ehdr.e_phnum > 32 || ehdr.e_phentsize != sizeof(Elf64_Phdr)) {
        fs_close(fd);
        return ELF_ERR_NO_LOAD;
    }

    uint32_t phdr_bytes = (uint32_t)ehdr.e_phnum * (uint32_t)sizeof(Elf64_Phdr);
    if (ehdr.e_phoff + phdr_bytes > st.size) {
        fs_close(fd);
        return ELF_ERR_READ;
    }

    /* 4. Read Program Header table */
    Elf64_Phdr ph[32];
    if (fs_seek(fd, (int32_t)ehdr.e_phoff, SEEK_SET) < 0 ||
        fs_read(fd, ph, phdr_bytes) != (int)phdr_bytes) {
        fs_close(fd);
        return ELF_ERR_READ;
    }

    /* 5. Build a fresh isolated address space for this executable */
    uint64_t *new_pml4 = vmm_create_address_space();
    if (!new_pml4) {
        fs_close(fd);
        return ELF_ERR_NO_MEM;
    }

    int load_count = 0;
    uint64_t highest_vaddr = ELF_USER_LOAD_BASE;

    for (uint16_t i = 0; i < ehdr.e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0) {
            continue;
        }

        uint64_t vaddr  = ph[i].p_vaddr;
        uint64_t filesz = ph[i].p_filesz;
        uint64_t memsz  = ph[i].p_memsz;
        uint64_t offset = ph[i].p_offset;
        uint32_t flags  = ph[i].p_flags;

        if (memsz < filesz ||
            vaddr < USER_SPACE_MIN || vaddr >= USER_HEAP_BASE ||
            memsz > (USER_HEAP_BASE - vaddr)) {
            KLOG_ERR("ELF Loader: Segment [%u] vaddr 0x%016lx out of allowed code/data range", i, vaddr);
            fs_close(fd);
            vmm_destroy_address_space(new_pml4);
            return ELF_ERR_BAD_ADDR;
        }

        if (offset > st.size || filesz > st.size - offset) {
            fs_close(fd);
            vmm_destroy_address_space(new_pml4);
            return ELF_ERR_READ;
        }

        uint64_t seg_start = page_align_down(vaddr);
        uint64_t seg_end   = page_align_up(vaddr + memsz);
        uint64_t num_pages = (seg_end - seg_start) / PAGE_SIZE;
        if (num_pages == 0) num_pages = 1;

        uint64_t page_flags = PAGE_PRESENT | PAGE_USER;
        if (flags & PF_W) page_flags |= PAGE_WRITABLE;

        /* Map pages one by one (or contiguously) and read segment bytes from disk */
        for (uint64_t p = 0; p < num_pages; p++) {
            uint64_t virt_page = seg_start + p * PAGE_SIZE;
            uint64_t phys_page = vmm_virt_to_phys(new_pml4, virt_page);
            if (!phys_page) {
                phys_page = pmm_alloc_frame();
                if (!phys_page) {
                    fs_close(fd);
                    vmm_destroy_address_space(new_pml4);
                    return ELF_ERR_NO_MEM;
                }
                memset((void *)phys_page, 0, PAGE_SIZE);
                if (vmm_map_page(new_pml4, virt_page, phys_page, page_flags) != 0) {
                    pmm_free_frame(phys_page);
                    fs_close(fd);
                    vmm_destroy_address_space(new_pml4);
                    return ELF_ERR_NO_MEM;
                }
            } else if (flags & PF_W) {
                /* Upgrade permissions if another segment shared this boundary page */
                vmm_map_page(new_pml4, virt_page, phys_page, page_flags);
            }
        }

        if (filesz > 0) {
            if (fs_seek(fd, (int32_t)offset, SEEK_SET) < 0) {
                fs_close(fd);
                vmm_destroy_address_space(new_pml4);
                return ELF_ERR_READ;
            }
            size_t remaining = (size_t)filesz;
            uint64_t cur_vaddr = vaddr;
            while (remaining > 0) {
                uint64_t page_off = cur_vaddr & (PAGE_SIZE - 1);
                size_t chunk = PAGE_SIZE - (size_t)page_off;
                if (chunk > remaining) chunk = remaining;

                uint64_t phys_page = vmm_virt_to_phys(new_pml4, page_align_down(cur_vaddr));
                if (!phys_page || fs_read(fd, (void *)(phys_page + page_off), chunk) != (int)chunk) {
                    fs_close(fd);
                    vmm_destroy_address_space(new_pml4);
                    return ELF_ERR_READ;
                }
                cur_vaddr += chunk;
                remaining -= chunk;
            }
        }

        if (vaddr + memsz > highest_vaddr) {
            highest_vaddr = vaddr + memsz;
        }
        load_count++;
    }

    fs_close(fd);

    if (load_count == 0) {
        vmm_destroy_address_space(new_pml4);
        return ELF_ERR_NO_LOAD;
    }

    /* 6. Allocate and map a fresh 16 KiB user stack in new_pml4 */
    uint64_t top_page_phys = 0;
    for (uint64_t s = 0; s < USER_STACK_PAGES; s++) {
        uint64_t frame_phys = pmm_alloc_frame();
        if (!frame_phys) {
            vmm_destroy_address_space(new_pml4);
            return ELF_ERR_NO_MEM;
        }
        memset((void *)frame_phys, 0, PAGE_SIZE);
        if (vmm_map_page(new_pml4, USER_STACK_BASE + s * PAGE_SIZE, frame_phys,
                         PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER) != 0) {
            pmm_free_frame(frame_phys);
            vmm_destroy_address_space(new_pml4);
            return ELF_ERR_NO_MEM;
        }
        if (s == USER_STACK_PAGES - 1) {
            top_page_phys = frame_phys;
        }
    }

    uint64_t new_rsp = USER_STACK_TOP - 16;
    uint64_t user_argv_ptr = 0;
    if (argc > 0 && argv && top_page_phys) {
        uint8_t *top_page = (uint8_t *)top_page_phys;
        uint32_t top_offset = PAGE_SIZE;

        uint64_t user_str_vaddrs[32];
        int max_args = (argc > 31) ? 31 : argc;

        for (int i = max_args - 1; i >= 0; i--) {
            size_t slen = strlen(argv[i]) + 1;
            if (top_offset < slen) break;
            top_offset -= (uint32_t)slen;
            memcpy(top_page + top_offset, argv[i], slen);
            user_str_vaddrs[i] = (USER_STACK_TOP - PAGE_SIZE) + top_offset;
        }

        top_offset &= ~0xFULL;

        uint32_t table_entries = 1 + 1 + max_args + 1;
        uint32_t table_bytes = table_entries * sizeof(uint64_t);

        if (top_offset >= table_bytes) {
            top_offset -= table_bytes;
            top_offset &= ~0xFULL;

            uint64_t *table = (uint64_t *)(top_page + top_offset);
            uint32_t idx = 0;

            table[idx++] = (uint64_t)max_args;
            user_argv_ptr = (USER_STACK_TOP - PAGE_SIZE) + top_offset + 8;

            for (int i = 0; i < max_args; i++) {
                table[idx++] = user_str_vaddrs[i];
            }
            table[idx++] = 0;
            table[idx++] = 0;

            new_rsp = (USER_STACK_TOP - PAGE_SIZE) + top_offset;
        }
    }

    /* 7. Commit new address space and free old one */
    uint64_t *old_pml4 = proc->pml4;
    proc->pml4            = new_pml4;
    proc->user_stack_top  = USER_STACK_TOP;
    proc->heap_start      = USER_HEAP_BASE;
    proc->heap_end        = USER_HEAP_BASE;
    proc->heap_mapped_end = USER_HEAP_BASE;

    if (proc == process_get_current()) {
        vmm_switch_address_space(proc->pml4);
    }
    if (old_pml4 && old_pml4 != vmm_get_kernel_pml4()) {
        vmm_destroy_address_space(old_pml4);
    }

    /* 8. Redirect process frame to ELF entry point in Ring 3 */
    frame->rip    = ehdr.e_entry;
    frame->rsp    = new_rsp;
    frame->rbp    = new_rsp;
    frame->cs     = 0x23;
    frame->ss     = 0x1B;
    frame->rflags = 0x202;

    frame->rax = 0; frame->rbx = 0; frame->rcx = 0; frame->rdx = 0;
    frame->rdi = (uint64_t)argc;
    frame->rsi = user_argv_ptr ? user_argv_ptr : (new_rsp + 8);
    frame->r8  = 0; frame->r9  = 0; frame->r10 = 0; frame->r11 = 0;
    frame->r12 = 0; frame->r13 = 0; frame->r14 = 0; frame->r15 = 0;

    const char *basename = kpath;
    for (const char *p = kpath; *p; p++) {
        if (*p == '/') basename = p + 1;
    }
    strncpy(proc->name, basename, sizeof(proc->name) - 1);
    proc->name[sizeof(proc->name) - 1] = '\0';

    proc->state = PROC_READY;
    return ELF_OK;
}
