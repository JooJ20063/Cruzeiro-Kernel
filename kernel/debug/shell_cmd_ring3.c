#include "shell_internal.h"
#include <kernel/vga.h>
#include <kernel/klog.h>
#include <kernel/sched.h>
#include <kernel/task.h>
#include <kernel/vfs.h>
#include <kernel/kmalloc.h>
#include <kernel/irq_guard.h>
#include <kernel/assert.h>

#ifndef __x86_64__
extern void user_test_entry(void);
extern void user_fault_test_entry(void);
extern void user_prot_kernel_read(void);
extern void user_prot_kernel_write(void);
extern void user_prot_text_write(void);
extern void user_ud_test_entry(void);
extern void user_gp_test_entry(void);
extern void user_aspace_test_entry(void);
extern uint8_t user_stack_top;

/* Keep in sync with fileio_path and fileio_payload in tests/ring3/user_test.s.
 * The file is a persistent RAMFS object, not process-owned memory. */
static const char ring3_fixture_path[] = "/ring3.txt";
static const uint8_t ring3_fixture_data[] = "CZK userspace file I/O works\n";
static uint8_t ring3_fixture_pending;

/* Criacao de tarefas de teste em Ring 3; implementacoes originais preservadas. */

void shell_cmd_ring3test(void)
{
    uintptr_t irq = irq_guard_enter();
    if (ring3_fixture_pending || vfs_resolve(ring3_fixture_path) != 0) {
        irq_guard_leave(irq);
        klog_warn("ring3test: existing fixture; collect tasks and run ring3clean (preexisting files protected)");
        return;
    }

    int pid = sched_create_user_task(
        "ring3-test", user_test_entry, (uintptr_t)&user_stack_top);
    if (pid < 0) {
        irq_guard_leave(irq);
        klog_warn("failed to create Ring 3 task");
        return;
    }
    ring3_fixture_pending = 1U;
    irq_guard_leave(irq);

    vga_puts("Ring 3 task created pid=");
    vga_putdec((uint32_t)pid);
    vga_puts("\n");
}

/* Explicit test-fixture cleanup. Current VFS remove is not reference-counted,
 * so require a quiescent system and reject any idle FD still holding the node.
 * Never remove a file that predates the test or whose contents changed. */
void shell_cmd_ring3clean(void)
{
    uintptr_t irq = irq_guard_enter();
    if (sched_current_pid() != 0U || sched_task_count() != 1U ||
        vmm_current_space() != vmm_kernel_space() ||
        vmm_address_space_count() != 0U) {
        irq_guard_leave(irq);
        klog_warn("ring3clean: collect all tasks first");
        return;
    }
    if (!ring3_fixture_pending) {
        irq_guard_leave(irq);
        klog_warn("ring3clean: no owned test fixture; nothing removed");
        return;
    }

    fs_node_t *node = vfs_resolve(ring3_fixture_path);
    if (node == 0) {
        ring3_fixture_pending = 0U;
        irq_guard_leave(irq);
        klog_warn("ring3clean: test did not create fixture");
        return;
    }
    process_t *idle = sched_current_process_ptr();
    KASSERT(idle != 0);
    for (uint32_t i = 0U; i < FD_TABLE_MAX; ++i) {
        if (idle->fds.entries[i].kind != FD_KIND_NONE &&
            idle->fds.entries[i].node == node) {
            irq_guard_leave(irq);
            klog_warn("ring3clean: fixture still open");
            return;
        }
    }

    uint8_t buffer[sizeof(ring3_fixture_data) - 1U];
    const uint32_t n = sizeof(buffer);
    if ((node->flags & (FS_FILE | FS_WRITABLE)) != (FS_FILE | FS_WRITABLE) ||
        node->size != n || read_fs(node, 0U, n, buffer) != n) {
        irq_guard_leave(irq);
        klog_warn("ring3clean: unexpected fixture; nothing removed");
        return;
    }
    for (uint32_t i = 0U; i < n; ++i) {
        if (buffer[i] != ring3_fixture_data[i]) {
            irq_guard_leave(irq);
            klog_warn("ring3clean: fixture contents changed; nothing removed");
            return;
        }
    }

    const uint32_t before = kmalloc_bytes_used();
    if (vfs_remove(ring3_fixture_path) != 0) {
        irq_guard_leave(irq);
        klog_warn("ring3clean: removal failed");
        return;
    }
    KASSERT(vfs_resolve(ring3_fixture_path) == 0);
    KASSERT(kheap_check());
    const uint32_t after = kmalloc_bytes_used();
    KASSERT(after < before);
    ring3_fixture_pending = 0U;
    irq_guard_leave(irq);

    vga_puts("ring3clean: FIXTURE RELEASE OK bytes=");
    vga_putdec(before - after);
    vga_puts("\n");
}

void shell_cmd_ring3fault(void) {
        int pid;

        pid = sched_create_user_task(
            "ring3-fault",
            user_fault_test_entry,
            (uintptr_t)&user_stack_top
        );

        if (pid < 0) {
            klog_warn("failed to create Ring 3 fault task");
            return;
        }

        vga_puts("Ring 3 fault task created pid=");
        vga_putdec((uint32_t)pid);
        vga_puts("\n");
    
}

void shell_cmd_ring3ud(void) {
        int pid = sched_create_user_task(
            "ring3-ud",
            user_ud_test_entry,
            (uintptr_t)&user_stack_top
        );

        if (pid < 0) {
            klog_warn("failed to create Ring 3 UD task");
            return;
        }

        vga_puts("Ring 3 UD task created pid=");
        vga_putdec((uint32_t)pid);
        vga_puts("\n");
    
}

void shell_cmd_ring3gp(void) {
        int pid = sched_create_user_task(
            "ring3-gp",
            user_gp_test_entry,
            (uintptr_t)&user_stack_top
        );

        if (pid < 0) {
            klog_warn("failed to create Ring 3 GP task");
            return;
        }

        vga_puts("Ring 3 GP task created pid=");
        vga_putdec((uint32_t)pid);
        vga_puts("\n");
    
}

void shell_cmd_ring3as(void) {
        int first = sched_create_user_task(
            "ring3-as-a",
            user_aspace_test_entry,
            (uintptr_t)&user_stack_top
        );
        int second = sched_create_user_task(
            "ring3-as-b",
            user_aspace_test_entry,
            (uintptr_t)&user_stack_top
        );

        if (first < 0 || second < 0) {
            klog_warn("failed to create address-space test tasks");
            return;
        }

        vga_puts("Ring 3 address-space tasks created pids=");
        vga_putdec((uint32_t)first);
        vga_puts(",");
        vga_putdec((uint32_t)second);
        vga_puts("\n");

}

/* Each task must fault independently; exit 99 means hardware allowed access. */
void shell_cmd_ring3prot(void)
{
    const char *names[] = {"prot-kread", "prot-kwrite", "prot-utext"};
    void (*entries[])(void) = {
        user_prot_kernel_read, user_prot_kernel_write, user_prot_text_write
    };
    for (uint32_t i = 0U; i < 3U; ++i) {
        int pid = sched_create_user_task(names[i], entries[i],
            (uintptr_t)&user_stack_top);
        if (pid < 0) {
            klog_warn("ring3prot: task creation failed; reap any started tasks");
            return;
        }
        vga_puts(names[i]);
        vga_puts(" pid=");
        vga_putdec((uint32_t)pid);
        vga_puts("\n");
    }
}

#endif /* !__x86_64__ */
