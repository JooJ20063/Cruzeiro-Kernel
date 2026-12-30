#include <kernel/vmm.h>
#include <kernel/pmm.h>
#include <kernel/assert.h>
#include <kernel/mm_test.h>
#include <kernel/irq_guard.h>
#include <arch/x86/paging.h>
#include <arch/x86/tlb.h>

/* x86 VMM backend: policy and hardware-table geometry are kept here. */
#define PAGE_SIZE       X86_PAGING_PAGE_SIZE
#define PAGE_ENTRIES    X86_PAGING_ENTRIES
#define PAGE_FRAME_MASK X86_PAGING_FRAME_MASK
#define PAGE_FLAGS_MASK X86_PAGING_FLAGS_MASK

_Static_assert(VMM_PAGE_PRESENT == X86_PAGING_PRESENT &&
               VMM_PAGE_RW == X86_PAGING_RW &&
               VMM_PAGE_USER == X86_PAGING_USER,
               "VMM flags must match the current x86 backend");

/* Tamanho da identidade mapeada na inicialização e máximo de espaços de usuário ativos */
#define VMM_BOOTSTRAP_MB       (ARCH_MM_BOOTSTRAP_IDENTITY_END / (1024U * 1024U))
#define VMM_MAX_ADDRESS_SPACES 32U
#define VMM_MAX_MAP_TARGETS	(VMM_MAX_ADDRESS_SPACES + 1U)

/*
 * PDE 1022 (0xFF800000 - 0xFFBFFFFF) is reserved for two temporary
 * physical slots and supervisor-only guarded kernel stack slots.
 * PDE 1023 remains available for future recursive paging.
 */
#define VMM_TEMP_SRC_ADDR       ARCH_MM_USER_MAX_ADDR
#define VMM_TEMP_DST_ADDR       (VMM_TEMP_SRC_ADDR + PAGE_SIZE)
#define VMM_TEMP_DIR_INDEX      1022U
#define KSTACK_FIRST ARCH_MM_KERNEL_STACK_START
#define KSTACK_SLOTS ARCH_MM_KERNEL_STACK_SLOTS
#define KSTACK_SPAN (2U * PAGE_SIZE)
#define KSTACK_END (KSTACK_FIRST + KSTACK_SLOTS * KSTACK_SPAN)

_Static_assert(VMM_KERNEL_STACK_SIZE == PAGE_SIZE &&
    KSTACK_FIRST == VMM_TEMP_DST_ADDR + PAGE_SIZE &&
    KSTACK_END <= VMM_TEMP_SRC_ADDR + VMM_MAP_BATCH_SPAN &&
    KSTACK_FIRST % KSTACK_SPAN == 0U, "Guarded stacks must fit the reserved PDE");

/* Page Directory estático do Kernel (alinhado em limite de página de 4KB) */
static uint32_t page_directory[PAGE_ENTRIES] __attribute__((aligned(4096)));
static uint32_t address_spaces[VMM_MAX_ADDRESS_SPACES];
static uint32_t address_space_count;
static uint8_t vmm_enabled;
static uint8_t temp_window_ready;
/* One allocated ordinary frame per live stack slot; zero means vacant. */
static uint32_t kernel_stack_frames[KSTACK_SLOTS];

typedef struct vmm_map_target {
	uint32_t *directory;
	uint32_t *table;
	uint32_t new_table_frame;
} vmm_map_target_t;

_Static_assert(PAGE_SIZE != 0U && (PAGE_SIZE & (PAGE_SIZE -1U)) == 0,
	"VMM Page must be a nonzero power of two");

_Static_assert(PAGE_SIZE == PMM_FRAME_SIZE && PAGE_SIZE == VMM_PAGE_SIZE,
    "VMM, PMM and x86 page sizes must match");
_Static_assert(ARCH_MM_BOOTSTRAP_IDENTITY_END % (1024U * 1024U) == 0U &&
    ARCH_MM_TABLE_FRAME_LIMIT <= ARCH_MM_KERNEL_HEAP_START &&
    ARCH_MM_KERNEL_HEAP_END <= ARCH_MM_BOOTSTRAP_IDENTITY_END &&
    ARCH_MM_KERNEL_HEAP_END <= VMM_USER_MIN_ADDR,
    "Paging structures must remain reachable and outside the kernel heap");
_Static_assert(VMM_TEMP_SRC_ADDR / VMM_MAP_BATCH_SPAN == VMM_TEMP_DIR_INDEX &&
    VMM_TEMP_DST_ADDR / VMM_MAP_BATCH_SPAN == VMM_TEMP_DIR_INDEX,
    "Temporary mappings must stay within the reserved x86 PDE");

_Static_assert(PAGE_ENTRIES * sizeof(uint32_t) == PAGE_SIZE,
	"Page table must occupy exactly one page");

_Static_assert(PAGE_ENTRIES * PAGE_SIZE == VMM_MAP_BATCH_SPAN,
    "VMM batch span must match the page table coverage");

_Static_assert(VMM_MAX_MAP_TARGETS * sizeof(vmm_map_target_t) <= 512U,
	"VMM transaction exceeds stack budget");

/* Zera um array de inteiros de 32 bits (4 bytes por palavra) */
static void mem_zero_u32(uint32_t *dst, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        dst[i] = 0U;
    }
}

/* Copia 'len' bytes entre dois endereços */
static void mem_copy_bytes(
    uint8_t *dst,
    const uint8_t *src,
    uint32_t len
) {
    for (uint32_t i = 0U; i < len; ++i) {
        dst[i] = src[i];
    }
}

/* Zera uma região de memória byte a byte */
static void mem_zero_bytes(uint8_t *dst, uint32_t len) {
    for (uint32_t i = 0U; i < len; ++i) {
        dst[i] = 0U;
    }
}

/* Retorna o menor valor entre dois inteiros sem sinal de 32 bits */
static uint32_t min_u32(uint32_t a, uint32_t b) {
    return (a < b) ? a : b;
}

/* Garante a existência de uma Page Table para o índice de diretório fornecido, alocando se necessário */
static uint32_t *vmm_ensure_table_for_directory(
    uint32_t *directory,
    uint32_t dir_idx
) {
    uint32_t frame;
    uint32_t *table;

    if (directory == 0 || dir_idx >= PAGE_ENTRIES) {
        return 0;
    }

    table = x86_paging_table(directory, dir_idx);
    if (table != 0) {
        return table;
    }

    /* Aloca um frame de memória física para a nova Page Table */
    frame = pmm_alloc_table_frame();
    if (frame == 0U) {
        return 0;
    }

    table = (uint32_t *)(uintptr_t)frame;
    mem_zero_u32(table, PAGE_ENTRIES);

    directory[dir_idx] =
        (frame & PAGE_FRAME_MASK) |
        VMM_PAGE_PRESENT |
        VMM_PAGE_RW;

    return table;
}

/* Prepara a janela virtual reservada para cópias e operações temporárias na memória física */
static int vmm_prepare_temp_window(void) {
    uint32_t *table;

    table = vmm_ensure_table_for_directory(
        page_directory,
        VMM_TEMP_DIR_INDEX
    );
    if (table == 0) {
        return -1;
    }

    table[x86_paging_table_index(VMM_TEMP_SRC_ADDR)] = 0U;
    table[x86_paging_table_index(VMM_TEMP_DST_ADDR)] = 0U;
    temp_window_ready = 1U;
    return 0;
}

/* Mapeia temporariamente um frame físico em um dos slots virtuais de trabalho */
static int vmm_temp_map_slot(
    uintptr_t virt_addr,
    uintptr_t phys_addr,
    uint32_t flags
) {
    uint32_t *directory;
    uint32_t *table;
    uint32_t table_idx;

    if (!vmm_enabled ||
        !temp_window_ready ||
        (virt_addr != VMM_TEMP_SRC_ADDR && virt_addr != VMM_TEMP_DST_ADDR)) {
        return -1;
    }

    directory =
        x86_paging_directory(x86_paging_read_root());
    table =
        x86_paging_table(
            directory,
            VMM_TEMP_DIR_INDEX
        );
    if (table == 0) {
        return -1;
    }

    table_idx = x86_paging_table_index(virt_addr);
    table[table_idx] =
        ((uint32_t)phys_addr & PAGE_FRAME_MASK) |
        VMM_PAGE_PRESENT |
        (flags & VMM_PAGE_RW);

    x86_tlb_invalidate_page(virt_addr);
    return 0;
}

/* Desfaz o mapeamento temporário e invalida a página na TLB */
static void vmm_temp_unmap_slot(uintptr_t virt_addr) {
    uint32_t *directory;
    uint32_t *table;

    if (!vmm_enabled ||
        !temp_window_ready ||
        (virt_addr != VMM_TEMP_SRC_ADDR && virt_addr != VMM_TEMP_DST_ADDR)) {
        return;
    }

    directory =
        x86_paging_directory(x86_paging_read_root());
    table =
        x86_paging_table(
            directory,
            VMM_TEMP_DIR_INDEX
        );
    if (table == 0) {
        return;
    }

    table[x86_paging_table_index(virt_addr)] = 0U;
    x86_tlb_invalidate_page(virt_addr);
}

/* Prepare a mapping target without modifying its existing page directory or page table */
static int vmm_prepare_map_target(
    vmm_map_target_t *target,
    uint32_t *directory,
    uint32_t dir_idx
) {
    target->directory = directory;
    target->table = 0;
    target->new_table_frame = 0U;

    if (!directory || dir_idx >= PAGE_ENTRIES)
    {
	return -1;
    }

    target->table = x86_paging_table(directory, dir_idx);

    if (target->table)
    {
	return 0;
    }

    uint32_t frame = pmm_alloc_table_frame();

    if (frame == 0U)
    {
	return -1;
    }

    target->new_table_frame = frame;
    target->table = (uint32_t *)(uintptr_t)frame;

    mem_zero_u32(target->table, PAGE_ENTRIES);

    return 0;
}

/*
 * Release resources acquired during preparation.
 *
 * No prepared page table may have been published before caling this funcion.
*/
static void vmm_abort_map_targets(
    vmm_map_target_t *targets,
    uint32_t count
) {
    while (count != 0U) 
    {
	--count;

	vmm_map_target_t *target = &targets[count];

	if (target->new_table_frame != 0U)
	{
	    KASSERT(pmm_is_table_frame(target->new_table_frame));
	    pmm_free_table_frame(target->new_table_frame);
	    KASSERT(!pmm_is_table_frame(target->new_table_frame));
	    target->new_table_frame = 0U;
	}

	target->table = 0;
	target->directory = 0;
    }
}

/* Mapeia uma página física em um endereço virtual dentro de um diretório de paginação específico */
static int vmm_map_page_in_directory(
    uint32_t *directory,
    uintptr_t virt_addr,
    uintptr_t phys_addr,
    uint32_t flags
) {
    uint32_t dir_idx;
    uint32_t table_idx;
    uint32_t page_flags;
    uint32_t *table;

    if (directory == 0 ||
        (virt_addr & (PAGE_SIZE - 1U)) != 0U ||
        (phys_addr & (PAGE_SIZE - 1U)) != 0U) {
        return -2;
    }

    dir_idx = x86_paging_directory_index(virt_addr);
    table_idx = x86_paging_table_index(virt_addr);
    page_flags =
        VMM_PAGE_PRESENT |
        (flags & (VMM_PAGE_RW | VMM_PAGE_USER));

    table = vmm_ensure_table_for_directory(directory, dir_idx);
    if (table == 0) {
        return -1;
    }

    /* Propaga a permissão de Usuário (Ring 3) para o diretório se requisitada */
    if ((flags & VMM_PAGE_USER) != 0U) {
        directory[dir_idx] |= VMM_PAGE_USER;
    }

    table[table_idx] =
        ((uint32_t)phys_addr & PAGE_FRAME_MASK) |
        page_flags;

    if (vmm_enabled &&
        directory == x86_paging_directory(x86_paging_read_root())) {
        x86_tlb_invalidate_page(virt_addr);
    }

    return 0;
}

/* Desfaz o mapeamento de uma página virtual e libera a Page Table caso ela fique vazia */
static int vmm_unmap_page_in_directory(
    uint32_t *directory,
    uintptr_t virt_addr
) {
    uint32_t dir_idx;
    uint32_t table_idx;
    uint32_t *table;
    uint8_t empty = 1U;

    if (directory == 0 ||
        (virt_addr & (PAGE_SIZE - 1U)) != 0U) {
        return -2;
    }

    dir_idx = x86_paging_directory_index(virt_addr);
    table_idx = x86_paging_table_index(virt_addr);

    table = x86_paging_table(directory, dir_idx);
    if (table == 0) {
        return -1;
    }

    table[table_idx] = 0U;

    /* Check for the last present page before invalidating translations. */
    for (uint32_t i = 0U; i < PAGE_ENTRIES; ++i) {
        if ((table[i] & VMM_PAGE_PRESENT) != 0U) {
            empty = 0U;
            break;
        }
    }

    uint32_t table_phys = 0U;
    /* The temporary window's table must survive even when all stack
     * and scratch PTEs are absent. */
    if (empty && dir_idx != VMM_TEMP_DIR_INDEX) {
        table_phys = directory[dir_idx] & PAGE_FRAME_MASK;
        KASSERT(pmm_is_table_frame(table_phys));
        directory[dir_idx] = 0U;
    }
    /* Invalidate after the final PTE/PDE writes, before reusing a table. */
    if (vmm_enabled &&
        directory == x86_paging_directory(x86_paging_read_root())) {
        x86_tlb_invalidate_page(virt_addr);
    }
    if (table_phys != 0U) {
        pmm_free_table_frame(table_phys);
        KASSERT(!pmm_is_table_frame(table_phys));
    }

    return 0;
}

/* Traduz um endereço virtual para endereço físico baseado nas tabelas de um diretório específico */
static uintptr_t vmm_translate_in_directory(
    uint32_t *directory,
    uintptr_t virt_addr
) {
    uint32_t dir_idx;
    uint32_t table_idx;
    uint32_t *table;
    uint32_t pte;

    if (directory == 0) {
        return 0U;
    }

    dir_idx = x86_paging_directory_index(virt_addr);
    table_idx = x86_paging_table_index(virt_addr);

    table = x86_paging_table(directory, dir_idx);
    if (table == 0) {
        return 0U;
    }

    pte = table[table_idx];
    if ((pte & VMM_PAGE_PRESENT) == 0U) {
        return 0U;
    }

    return
        (uintptr_t)(pte & PAGE_FRAME_MASK) |
        (virt_addr & (PAGE_SIZE - 1U));
}

/* Obtém as flags efetivas de proteção (PRESENT, RW, USER) de um endereço virtual */
static int vmm_get_page_flags_in_directory(
    uint32_t *directory,
    uintptr_t virt_addr,
    uint32_t *flags_out
) {
    uint32_t dir_idx;
    uint32_t table_idx;
    uint32_t *table;
    uint32_t pde;
    uint32_t pte;
    uint32_t flags;

    if (directory == 0 || flags_out == 0) {
        return -1;
    }

    dir_idx = x86_paging_directory_index(virt_addr);
    table_idx = x86_paging_table_index(virt_addr);

    if (dir_idx >= PAGE_ENTRIES) {
        return -1;
    }

    pde = directory[dir_idx];
    if ((pde & VMM_PAGE_PRESENT) == 0U) {
        return -1;
    }

    table = x86_paging_table(directory, dir_idx);
    if (table == 0) {
        return -1;
    }

    pte = table[table_idx];
    if ((pte & VMM_PAGE_PRESENT) == 0U) {
        return -1;
    }

    flags = VMM_PAGE_PRESENT;

    /* A permissão final é a interseção entre o Page Directory Entry e a Page Table Entry */
    if ((pde & VMM_PAGE_USER) != 0U &&
        (pte & VMM_PAGE_USER) != 0U) {
        flags |= VMM_PAGE_USER;
    }

    if ((pde & VMM_PAGE_RW) != 0U &&
        (pte & VMM_PAGE_RW) != 0U) {
        flags |= VMM_PAGE_RW;
    }

    *flags_out = flags;
    return 0;
}

/* Altera as flags de controle de uma página mantendo a base física */
static int vmm_set_page_flags_in_directory(
    uint32_t *directory,
    uintptr_t virt_addr,
    uint32_t flags
) {
    uint32_t dir_idx;
    uint32_t table_idx;
    uint32_t *table;
    uint32_t pte;

    if (directory == 0 ||
        (virt_addr & (PAGE_SIZE - 1U)) != 0U) {
        return -1;
    }

    dir_idx = x86_paging_directory_index(virt_addr);
    table_idx = x86_paging_table_index(virt_addr);
    table = x86_paging_table(directory, dir_idx);

    if (table == 0) {
        return -1;
    }

    pte = table[table_idx];
    if ((pte & VMM_PAGE_PRESENT) == 0U) {
        return -1;
    }

    table[table_idx] =
        (pte & PAGE_FRAME_MASK) |
        VMM_PAGE_PRESENT |
        (flags & (VMM_PAGE_RW | VMM_PAGE_USER));

    if ((flags & VMM_PAGE_USER) != 0U) {
        directory[dir_idx] |= VMM_PAGE_USER;
    }

    if (vmm_enabled &&
        directory == x86_paging_directory(x86_paging_read_root())) {
        x86_tlb_invalidate_page(virt_addr);
    }

    return 0;
}

/* Registra um novo espaço de endereçamento (CR3 de processo de usuário) na tabela do VMM */
static int vmm_register_address_space(uint32_t cr3) {
    if (address_space_count >= VMM_MAX_ADDRESS_SPACES) {
        return -1;
    }

    address_spaces[address_space_count++] =
        cr3 & PAGE_FRAME_MASK;

    return 0;
}

/* Remove um espaço de endereçamento registrado da tabela do VMM */
static void vmm_unregister_address_space(uint32_t cr3) {
    uint32_t target = cr3 & PAGE_FRAME_MASK;

    for (uint32_t i = 0U; i < address_space_count; ++i) {
        if (address_spaces[i] == target) {
            for (uint32_t j = i + 1U;
                 j < address_space_count;
                 ++j) {
                address_spaces[j - 1U] =
                    address_spaces[j];
            }

            address_space_count--;
            address_spaces[address_space_count] = 0U;
            return;
        }
    }
}

/* Verifica se determinado CR3 está cadastrado como espaço de endereçamento ativo */
static uint8_t vmm_address_space_registered(uint32_t cr3) {
    uint32_t target = cr3 & PAGE_FRAME_MASK;

    for (uint32_t i = 0U; i < address_space_count; ++i) {
        if (address_spaces[i] == target) {
            return 1U;
        }
    }

    return 0U;
}

/* Mapeia diretamente (Identity Map) os primeiros 'megabytes' para inicialização do Kernel */
static void vmm_map_identity(uint32_t megabytes) {
    uintptr_t limit =
        (uintptr_t)megabytes * 1024U * 1024U;

    if (megabytes > VMM_BOOTSTRAP_MB) {
        limit =
            (uintptr_t)VMM_BOOTSTRAP_MB *
            1024U *
            1024U;
    }

    mem_zero_u32(page_directory, PAGE_ENTRIES);

    for (uintptr_t addr = PAGE_SIZE;
         addr < limit;
         addr += PAGE_SIZE) {
        int result = vmm_map_page_in_directory(
            page_directory,
            addr,
            addr,
            VMM_PAGE_RW
        );
        KASSERT(result == 0);
    }
}

/**
 * Inicializa o subsistema de memória virtual (VMM).
 * Mapeia os primeiros 16MB em identidade, ativa a paginação de 32 bits configurando
 * os bits PG e WP no registrador CR0 e carrega o Page Directory padrão no CR3.
 */
void vmm_init(void) {

    address_space_count = 0U;
    temp_window_ready = 0U;
    mem_zero_u32(kernel_stack_frames, KSTACK_SLOTS);
    for (uint32_t i = 0U;
         i < VMM_MAX_ADDRESS_SPACES;
         ++i) {
        address_spaces[i] = 0U;
    }

    vmm_map_identity(VMM_BOOTSTRAP_MB);
    int result = vmm_prepare_temp_window();
    KASSERT(result == 0);

    x86_paging_enable((uint32_t)(uintptr_t)page_directory);

    vmm_enabled = 1U;
}

/* Informa se o subsistema de paginação virtual foi ativado */
uint8_t vmm_is_enabled(void) {
    return vmm_enabled;
}

/* Informa se o bit de Write Protect (CR0.WP) está ativado */
uint8_t vmm_wp_is_enabled(void) {
    return x86_paging_wp_enabled();
}

uintptr_t vmm_fault_address(void)
{
    return x86_paging_fault_address();
}

/* Only this backend encodes/decodes hardware roots as opaque handles. */
static vmm_space_t x86_space_from_root(uint32_t root)
{
    return (vmm_space_t)(uintptr_t)root;
}

static uint32_t x86_root_from_space(vmm_space_t space)
{
    const uintptr_t raw = (uintptr_t)space;
    /* Do not normalize attempts to pass tag bits or non-i386 addresses. */
    if (raw != (raw & (uintptr_t)PAGE_FRAME_MASK)) return 0U;
    return (uint32_t)raw;
}

static uint32_t vmm_kernel_root(void)
{
    return (uint32_t)(uintptr_t)page_directory & PAGE_FRAME_MASK;
}

vmm_space_t vmm_kernel_space(void)
{
    return x86_space_from_root(vmm_kernel_root());
}

vmm_space_t vmm_current_space(void)
{
    if (!vmm_enabled) return VMM_SPACE_NONE;
    return x86_space_from_root(x86_paging_read_root());
}

uintptr_t vmm_space_debug_id(vmm_space_t space)
{
    return (uintptr_t)x86_root_from_space(space);
}

uint8_t vmm_space_is_private(vmm_space_t space)
{
    const uintptr_t irq = irq_guard_enter();
    const uint32_t root = x86_root_from_space(space);
    const uint8_t valid = root != 0U && vmm_address_space_registered(root);
    irq_guard_leave(irq);
    return valid;
}

/* Switching an inactive root loads CR3 and invalidates non-global entries. */
void vmm_switch_address_space(vmm_space_t space)
{
    if (!vmm_enabled) return;
    const uint32_t target = (space == VMM_SPACE_NONE)
        ? vmm_kernel_root() : x86_root_from_space(space);
    KASSERT(target != 0U);
    KASSERT(target == vmm_kernel_root() || vmm_address_space_registered(target));
    if (target != x86_paging_read_root()) x86_paging_load_root(target);
}

/*
 * Private teardown: target is a directory frame owned by this VMM.
 * Used for both unpublished construction rollback and registered teardown.
 * Caller holds the IRQ guard and has detached the target from the registry/CPU.
 */
static void vmm_release_directory(uint32_t target, uint8_t release_user)
{
    KASSERT(target != 0U && target != vmm_kernel_root());
    KASSERT(pmm_is_table_frame(target));
    KASSERT(!vmm_address_space_registered(target));
    KASSERT(!vmm_enabled || target != x86_paging_read_root());

    uint32_t *directory = x86_paging_directory(target);
    for (uint32_t dir_idx = 0U; dir_idx < PAGE_ENTRIES; ++dir_idx) {
        uint32_t pde = directory[dir_idx];
        if ((pde & VMM_PAGE_PRESENT) == 0U) {
            continue;
        }

        uint32_t table_frame = pde & PAGE_FRAME_MASK;
        KASSERT(table_frame != target);
        KASSERT(pmm_is_table_frame(table_frame));
        uint32_t *table = (uint32_t *)(uintptr_t)table_frame;

        /* Detach the PDE before returning any backing resources. */
        directory[dir_idx] = 0U;
        for (uint32_t i = 0U; i < PAGE_ENTRIES; ++i) {
            uint32_t pte = table[i];
            table[i] = 0U;
            if ((pte & (VMM_PAGE_PRESENT | VMM_PAGE_USER)) ==
                (VMM_PAGE_PRESENT | VMM_PAGE_USER)) {
                /* A partially constructed clone owns no user data. */
                KASSERT(release_user != 0U);
                const uint32_t frame = pte & PAGE_FRAME_MASK;
                KASSERT(pmm_is_user_frame(frame));
                pmm_free_user_frame(frame);
                KASSERT(!pmm_is_user_frame(frame));
            }
        }
        pmm_free_table_frame(table_frame);
        KASSERT(!pmm_is_table_frame(table_frame));
    }

    pmm_free_table_frame(target);
    KASSERT(!pmm_is_table_frame(target));
}

/*
 * Serialize cloning and registration against global maps and scheduler
 * teardown. Publish only after every private table has been prepared.
 */
vmm_space_t vmm_create_address_space(void)
{
    const uintptr_t irq = irq_guard_enter();
    if (!vmm_enabled || address_space_count >= VMM_MAX_ADDRESS_SPACES) {
        irq_guard_leave(irq);
        return VMM_SPACE_NONE;
    }

    const uint32_t before = pmm_free_frame_count();
    const uint32_t spaces_before = address_space_count;
    uint32_t directory_frame = pmm_alloc_table_frame();
    if (directory_frame == 0U) {
        irq_guard_leave(irq);
        return VMM_SPACE_NONE;
    }

    KASSERT(pmm_is_table_frame(directory_frame));
    uint32_t *directory = x86_paging_directory(directory_frame);
    mem_zero_u32(directory, PAGE_ENTRIES);
    uint32_t acquired = 1U;

    for (uint32_t dir_idx = 0U; dir_idx < PAGE_ENTRIES; ++dir_idx) {
        uint32_t src_pde = page_directory[dir_idx];
        if ((src_pde & VMM_PAGE_PRESENT) == 0U) {
            continue;
        }

        uint32_t table_frame = pmm_alloc_table_frame();
        if (table_frame == 0U) {
            goto rollback;
        }

        KASSERT(pmm_is_table_frame(table_frame));
        uint32_t *src_table =
            (uint32_t *)(uintptr_t)(src_pde & PAGE_FRAME_MASK);
        uint32_t *dst_table = (uint32_t *)(uintptr_t)table_frame;

        /* The cloned kernel mappings are borrowed, never user-owned. */
        for (uint32_t i = 0U; i < PAGE_ENTRIES; ++i) {
            dst_table[i] = src_table[i] & ~VMM_PAGE_USER;
        }
        directory[dir_idx] =
            (table_frame & PAGE_FRAME_MASK) |
            ((src_pde & PAGE_FLAGS_MASK) & ~VMM_PAGE_USER);
        ++acquired;
    }

    KASSERT(!vmm_address_space_registered(directory_frame));
    if (vmm_register_address_space(directory_frame) != 0) {
        goto rollback;
    }

    KASSERT(address_space_count == spaces_before + 1U);
    KASSERT(before >= acquired);
    KASSERT(pmm_free_frame_count() == before - acquired);
    irq_guard_leave(irq);
    return x86_space_from_root(directory_frame);

rollback:
    vmm_release_directory(directory_frame, 0U);
    KASSERT(address_space_count == spaces_before);
    KASSERT(pmm_free_frame_count() == before);
    irq_guard_leave(irq);
    return VMM_SPACE_NONE;
}

/* Only a registered address space is a valid public destruction target. */
void vmm_destroy_address_space(vmm_space_t space)
{
    const uint32_t target = x86_root_from_space(space);
    const uintptr_t irq = irq_guard_enter();

    if (target == 0U || target == vmm_kernel_root() ||
        !vmm_address_space_registered(target)) {
        irq_guard_leave(irq);
        return;
    }

    KASSERT(pmm_is_table_frame(target));
    const uint32_t spaces_before = address_space_count;
    if (vmm_enabled && target == x86_paging_read_root()) {
        vmm_switch_address_space(vmm_kernel_space());
    }

    vmm_unregister_address_space(target);
    KASSERT(address_space_count == spaces_before - 1U);
    vmm_release_directory(target, 1U);
    irq_guard_leave(irq);
}

/* Retorna o número atual de espaços de endereçamento registrados */
uint32_t vmm_address_space_count(void) {
    return address_space_count;
}

/* Retorna 1 se a janela de mapeamento temporário estiver pronta para ser utilizada */
uint8_t vmm_temp_window_is_ready(void) {
    return temp_window_ready;
}

/* Copia dados de um buffer virtual no Kernel diretamente para um endereço físico */
int vmm_copy_to_phys(
    uintptr_t phys_addr,
    const void *src,
    uint32_t len
) {
    const uint8_t *source = (const uint8_t *)src;
    uintptr_t flags;

    if (len == 0U) {
        return 0;
    }

    if (source == 0 || !temp_window_ready) {
        return -1;
    }

    flags = irq_guard_enter();

    while (len != 0U) {
        uintptr_t frame =
            phys_addr & (uintptr_t)PAGE_FRAME_MASK;
        uint32_t offset =
            (uint32_t)(phys_addr & (PAGE_SIZE - 1U));
        uint32_t chunk =
            min_u32(len, PAGE_SIZE - offset);

        if (vmm_temp_map_slot(
                VMM_TEMP_DST_ADDR,
                frame,
                VMM_PAGE_RW) != 0) {
            irq_guard_leave(flags);
            return -2;
        }

        mem_copy_bytes(
            (uint8_t *)(uintptr_t)
                (VMM_TEMP_DST_ADDR + offset),
            source,
            chunk
        );

        vmm_temp_unmap_slot(VMM_TEMP_DST_ADDR);

        source += chunk;
        phys_addr += chunk;
        len -= chunk;
    }

    irq_guard_leave(flags);
    return 0;
}

/* Copia dados de um endereço físico de memória para um buffer virtual no Kernel */
int vmm_copy_from_phys(
    void *dst,
    uintptr_t phys_addr,
    uint32_t len
) {
    uint8_t *dest = (uint8_t *)dst;
    uintptr_t flags;

    if (len == 0U) {
        return 0;
    }

    if (dest == 0 || !temp_window_ready) {
        return -1;
    }

    flags = irq_guard_enter();

    while (len != 0U) {
        uintptr_t frame =
            phys_addr & (uintptr_t)PAGE_FRAME_MASK;
        uint32_t offset =
            (uint32_t)(phys_addr & (PAGE_SIZE - 1U));
        uint32_t chunk =
            min_u32(len, PAGE_SIZE - offset);

        if (vmm_temp_map_slot(
                VMM_TEMP_SRC_ADDR,
                frame,
                0U) != 0) {
            irq_guard_leave(flags);
            return -2;
        }

        mem_copy_bytes(
            dest,
            (const uint8_t *)(uintptr_t)
                (VMM_TEMP_SRC_ADDR + offset),
            chunk
        );

        vmm_temp_unmap_slot(VMM_TEMP_SRC_ADDR);

        dest += chunk;
        phys_addr += chunk;
        len -= chunk;
    }

    irq_guard_leave(flags);
    return 0;
}

/* Copia dados diretamente entre dois endereços físicos de memória utilizando as duas janelas temporárias */
int vmm_copy_phys(
    uintptr_t dst_phys,
    uintptr_t src_phys,
    uint32_t len
) {
    uintptr_t flags;

    if (len == 0U) {
        return 0;
    }

    if (!temp_window_ready) {
        return -1;
    }

    flags = irq_guard_enter();

    while (len != 0U) {
        uintptr_t src_frame =
            src_phys & (uintptr_t)PAGE_FRAME_MASK;
        uintptr_t dst_frame =
            dst_phys & (uintptr_t)PAGE_FRAME_MASK;
        uint32_t src_offset =
            (uint32_t)(src_phys & (PAGE_SIZE - 1U));
        uint32_t dst_offset =
            (uint32_t)(dst_phys & (PAGE_SIZE - 1U));
        uint32_t chunk =
            min_u32(
                len,
                min_u32(
                    PAGE_SIZE - src_offset,
                    PAGE_SIZE - dst_offset
                )
            );

        if (vmm_temp_map_slot(
                VMM_TEMP_SRC_ADDR,
                src_frame,
                0U) != 0) {
            irq_guard_leave(flags);
            return -2;
        }

        if (vmm_temp_map_slot(
                VMM_TEMP_DST_ADDR,
                dst_frame,
                VMM_PAGE_RW) != 0) {
            vmm_temp_unmap_slot(VMM_TEMP_SRC_ADDR);
            irq_guard_leave(flags);
            return -3;
        }

        mem_copy_bytes(
            (uint8_t *)(uintptr_t)
                (VMM_TEMP_DST_ADDR + dst_offset),
            (const uint8_t *)(uintptr_t)
                (VMM_TEMP_SRC_ADDR + src_offset),
            chunk
        );

        vmm_temp_unmap_slot(VMM_TEMP_DST_ADDR);
        vmm_temp_unmap_slot(VMM_TEMP_SRC_ADDR);

        dst_phys += chunk;
        src_phys += chunk;
        len -= chunk;
    }

    irq_guard_leave(flags);
    return 0;
}

/* Zera uma área de memória física preenchendo os frames correspondentes com zero */
int vmm_zero_phys(uintptr_t phys_addr, uint32_t len) {
    uintptr_t flags;

    if (len == 0U) {
        return 0;
    }

    if (!temp_window_ready) {
        return -1;
    }

    flags = irq_guard_enter();

    while (len != 0U) {
        uintptr_t frame =
            phys_addr & (uintptr_t)PAGE_FRAME_MASK;
        uint32_t offset =
            (uint32_t)(phys_addr & (PAGE_SIZE - 1U));
        uint32_t chunk =
            min_u32(len, PAGE_SIZE - offset);

        if (vmm_temp_map_slot(
                VMM_TEMP_DST_ADDR,
                frame,
                VMM_PAGE_RW) != 0) {
            irq_guard_leave(flags);
            return -2;
        }

        mem_zero_bytes(
            (uint8_t *)(uintptr_t)
                (VMM_TEMP_DST_ADDR + offset),
            chunk
        );

        vmm_temp_unmap_slot(VMM_TEMP_DST_ADDR);

        phys_addr += chunk;
        len -= chunk;
    }

    irq_guard_leave(flags);
    return 0;
}

/*
 * Claim the caller's exclusive ordinary frame before exposing it in a
 * private userspace PTE. Any map failure cancels the claim, leaving data
 * frame ownership with the caller. Caller holds the IRQ guard.
 */
static int vmm_map_owned_user_frame(
    uint32_t *directory, uintptr_t virt, uint32_t phys, uint32_t flags)
{
    if (pmm_claim_user_frame(phys) != 0) {
        return -4;
    }

    int result = vmm_map_page_in_directory(
        directory, virt, phys, VMM_PAGE_USER | (flags & VMM_PAGE_RW));
    if (result != 0) {
        int unclaimed = pmm_unclaim_user_frame(phys);
        KASSERT(unclaimed == 0);
        return result;
    }

    KASSERT(pmm_is_user_frame(phys));
    return 0;
}

/*
 * A frame-backed journal avoids heap recursion and a large kernel stack.
 * Each block records contiguous virtual pages; blocks may be published in
 * reverse order because the destination CR3 is inactive.
 */
#define VMM_CLONE_BLOCK_FRAMES (PAGE_ENTRIES - 3U)
typedef struct vmm_clone_block {
    uint32_t next;
    uint32_t start;
    uint32_t count;
    uint32_t frames[VMM_CLONE_BLOCK_FRAMES];
} vmm_clone_block_t;

_Static_assert(sizeof(vmm_clone_block_t) == PAGE_SIZE,
    "Clone journal must fit exactly one table frame");

/* Release journal metadata and, on abort, every unpublished private frame. */
static void vmm_clone_release(uint32_t head, uint8_t abort)
{
    while (head != 0U) {
        KASSERT(pmm_is_table_frame(head));
        vmm_clone_block_t *block = (vmm_clone_block_t *)(uintptr_t)head;
        KASSERT(block->count <= VMM_CLONE_BLOCK_FRAMES);
        uint32_t next = block->next;
        if (abort) {
            for (uint32_t i = 0U; i < block->count; ++i) {
                uint32_t frame = block->frames[i];
                KASSERT(pmm_is_user_frame(frame));
                /* No PTE has ever exposed this claim. */
                pmm_free_user_frame(frame);
                KASSERT(!pmm_is_user_frame(frame));
            }
        }
        pmm_free_table_frame(head);
        KASSERT(!pmm_is_table_frame(head));
        head = next;
    }
}

/*
 * Legacy linked Ring-3 template clone, not fork/COW. The source must be
 * explicitly user-accessible and the inactive destination must still hold
 * the borrowed supervisor mappings. Prepare all private frames and claims
 * before changing any destination PDE/PTE.
 */
int vmm_clone_user_range(
    vmm_space_t space, uintptr_t start, uintptr_t end, uint32_t flags)
{
    const uint32_t target = x86_root_from_space(space);
    const uintptr_t irq = irq_guard_enter();
    if (target == 0U || target == vmm_kernel_root() ||
        !vmm_address_space_registered(target) ||
        target == x86_paging_read_root() ||
        start < PAGE_SIZE || start >= end || end > VMM_USER_MAX_ADDR) {
        irq_guard_leave(irq);
        return -1;
    }
    const uintptr_t page_start = start & ~(uintptr_t)(PAGE_SIZE - 1U);
    const uintptr_t page_end = (end + PAGE_SIZE - 1U) &
                               ~(uintptr_t)(PAGE_SIZE - 1U);
    uint32_t *directory = x86_paging_directory(target);

    /* Validate the whole range before acquiring any resources. */
    for (uintptr_t addr = page_start; addr < page_end; addr += PAGE_SIZE) {
        uint32_t src_flags = 0U;
        const uint32_t dir_idx = x86_paging_directory_index(addr);
        uint32_t *table = x86_paging_table(directory, dir_idx);
        uintptr_t source = vmm_translate_in_directory(page_directory, addr);
        if (source == 0U ||
            vmm_get_page_flags_in_directory(page_directory, addr, &src_flags) != 0 ||
            (src_flags & VMM_PAGE_USER) == 0U ||
            ((flags & VMM_PAGE_RW) != 0U && (src_flags & VMM_PAGE_RW) == 0U) ||
            table == 0 ||
            ((flags & VMM_PAGE_RW) != 0U && (directory[dir_idx] & VMM_PAGE_RW) == 0U) ||
            (table[x86_paging_table_index(addr)] & (VMM_PAGE_PRESENT | VMM_PAGE_USER)) !=
                VMM_PAGE_PRESENT ||
            vmm_translate_in_directory(directory, addr) != source) {
            irq_guard_leave(irq);
            return -3;
        }
        KASSERT(pmm_is_table_frame(directory[dir_idx] & PAGE_FRAME_MASK));
    }

    const uint32_t before = pmm_free_frame_count();
    const uint32_t expected = (uint32_t)((page_end - page_start) / PAGE_SIZE);
    uint32_t head = 0U, prepared = 0U;
    vmm_clone_block_t *block = 0;
    int result = -4;

    /* Phase 1: allocate, copy and claim, without publishing any PTE. */
    for (uintptr_t addr = page_start; addr < page_end; addr += PAGE_SIZE) {
        if (block == 0 || block->count == VMM_CLONE_BLOCK_FRAMES) {
            uint32_t metadata = pmm_alloc_table_frame();
            if (metadata == 0U) goto rollback;
            KASSERT(pmm_is_table_frame(metadata));
            block = (vmm_clone_block_t *)(uintptr_t)metadata;
            block->next = head;
            block->start = (uint32_t)addr;
            block->count = 0U;
            head = metadata;
        }

        uint32_t frame = pmm_alloc_frame();
        if (frame == 0U) goto rollback;
        uintptr_t source = vmm_translate_in_directory(page_directory, addr);
        if (vmm_copy_phys(frame, source & PAGE_FRAME_MASK, PAGE_SIZE) != 0) {
            pmm_free_frame(frame);
            result = -6;
            goto rollback;
        }
        if (pmm_claim_user_frame(frame) != 0) {
            pmm_free_frame(frame);
            result = -5;
            goto rollback;
        }
        block->frames[block->count++] = frame;
        ++prepared;
    }

    KASSERT(prepared == expected);
    KASSERT(target != x86_paging_read_root());
    KASSERT(before >= expected);

    /* Validate journal and existing tables before publishing anything. */
    uint32_t validated = 0U;
    for (uint32_t node = head; node != 0U;) {
        KASSERT(pmm_is_table_frame(node));
        block = (vmm_clone_block_t *)(uintptr_t)node;
        KASSERT(block->count != 0U && block->count <= VMM_CLONE_BLOCK_FRAMES);
        for (uint32_t i = 0U; i < block->count; ++i) {
            uintptr_t addr = (uintptr_t)block->start + (uintptr_t)i * PAGE_SIZE;
            KASSERT(addr >= page_start && addr < page_end);
            uint32_t *table = x86_paging_table(directory, x86_paging_directory_index(addr));
            KASSERT(table != 0);
            KASSERT((table[x86_paging_table_index(addr)] & (VMM_PAGE_PRESENT | VMM_PAGE_USER))
                == VMM_PAGE_PRESENT);
            KASSERT(pmm_is_user_frame(block->frames[i]));
            ++validated;
        }
        node = block->next;
    }
    KASSERT(validated == expected);

    /* Phase 2: publish in existing tables; no fallible operation remains.
     * The inactive CR3 will receive a fresh TLB on its next activation. */
    const uint32_t page_flags = VMM_PAGE_PRESENT | VMM_PAGE_USER |
                                (flags & VMM_PAGE_RW);
    for (uint32_t node = head; node != 0U;) {
        block = (vmm_clone_block_t *)(uintptr_t)node;
        for (uint32_t i = 0U; i < block->count; ++i) {
            uintptr_t addr = (uintptr_t)block->start + (uintptr_t)i * PAGE_SIZE;
            uint32_t dir_idx = x86_paging_directory_index(addr);
            uint32_t *table = x86_paging_table(directory, dir_idx);
            directory[dir_idx] |= VMM_PAGE_USER;
            table[x86_paging_table_index(addr)] = block->frames[i] | page_flags;
        }
        node = block->next;
    }
    vmm_clone_release(head, 0U);
    KASSERT(pmm_free_frame_count() == before - expected);
    irq_guard_leave(irq);
    return 0;

rollback:
    vmm_clone_release(head, 1U);
    KASSERT(pmm_free_frame_count() == before);
    irq_guard_leave(irq);
    return result;
}

/* A successful private map transfers an exclusive frame to VMM ownership. */
int vmm_map_user_page(
    vmm_space_t space, uintptr_t virt_addr, uintptr_t phys_addr, uint32_t flags)
{
    uint32_t target = x86_root_from_space(space);
    const uintptr_t irq = irq_guard_enter();

    if (target == 0U || target == vmm_kernel_root() ||
        !vmm_address_space_registered(target)) {
        irq_guard_leave(irq);
        return -1;
    }
    if ((virt_addr & (PAGE_SIZE - 1U)) != 0U ||
        (phys_addr & (PAGE_SIZE - 1U)) != 0U ||
        virt_addr < VMM_USER_MIN_ADDR || virt_addr >= VMM_USER_MAX_ADDR) {
        irq_guard_leave(irq);
        return -2;
    }

    uint32_t *directory = x86_paging_directory(target);
    if (vmm_translate_in_directory(directory, virt_addr) != 0U) {
        irq_guard_leave(irq);
        return -3;
    }
    int result = vmm_map_owned_user_frame(
        directory, virt_addr, (uint32_t)phys_addr, flags);
    irq_guard_leave(irq);
    return result;
}

/* Atualiza as permissões de acesso de uma página no espaço de usuário do CR3 fornecido */
int vmm_set_user_page_flags(
    vmm_space_t space,
    uintptr_t virt_addr,
    uint32_t flags
) {
    uint32_t target = x86_root_from_space(space);
    uint32_t *directory;
    uint32_t current_flags;

    if (target == 0U ||
        target == vmm_kernel_root() ||
        !vmm_address_space_registered(target)) {
        return -1;
    }

    if ((virt_addr & (PAGE_SIZE - 1U)) != 0U ||
        virt_addr < VMM_USER_MIN_ADDR ||
        virt_addr >= VMM_USER_MAX_ADDR) {
        return -2;
    }

    directory = x86_paging_directory(target);

    if (vmm_get_page_flags_in_directory(
            directory,
            virt_addr,
            &current_flags) != 0 ||
        (current_flags & VMM_PAGE_USER) == 0U) {
        return -3;
    }

    return vmm_set_page_flags_in_directory(
        directory,
        virt_addr,
        VMM_PAGE_USER | (flags & VMM_PAGE_RW)
    );
}

/* Traduz um endereço virtual para endereço físico em um espaço de endereçamento (CR3) específico */
uintptr_t vmm_translate_address_space(
    vmm_space_t space,
    uintptr_t virt_addr
) {
    uint32_t target = x86_root_from_space(space);

    if (target == vmm_kernel_root()) {
        return vmm_translate_in_directory(
            page_directory,
            virt_addr
        );
    }

    if (target == 0U ||
        !vmm_address_space_registered(target)) {
        return 0U;
    }

    return vmm_translate_in_directory(
        x86_paging_directory(target),
        virt_addr
    );
}

/* Consulta as flags de uma página dentro de determinado espaço de endereçamento (CR3) */
int vmm_get_page_flags_address_space(
    vmm_space_t space,
    uintptr_t virt_addr,
    uint32_t *flags_out
) {
    uint32_t target = x86_root_from_space(space);

    if (flags_out == 0) {
        return -1;
    }

    if (target == vmm_kernel_root()) {
        return vmm_get_page_flags_in_directory(
            page_directory,
            virt_addr,
            flags_out
        );
    }

    if (target == 0U ||
        !vmm_address_space_registered(target)) {
        return -1;
    }

    return vmm_get_page_flags_in_directory(
        x86_paging_directory(target),
        virt_addr,
        flags_out
    );
}

/*
 * Map a contiguous virtual range atomically across the kernel and all
 * registered address spaces. The range must fit within a single PDE,
 * as does the current kernel heap. The caller owns the data frames and
 * keeps the frame array valid and outside the target range until return.
 * The current UP kernel serializes publication by masking interrupts.
 */
static int vmm_map_pages_internal(
    uintptr_t virt_addr,
    const uint32_t *frames,
    uint32_t page_count,
    uint32_t flags,
    uint8_t stack_mapping
) {
    const uint32_t dir_idx = x86_paging_directory_index(virt_addr);
    const uint32_t table_idx = x86_paging_table_index(virt_addr);

    if (dir_idx == VMM_TEMP_DIR_INDEX &&
        (!stack_mapping || page_count != 1U || flags != VMM_PAGE_RW ||
         virt_addr < KSTACK_FIRST + PAGE_SIZE || virt_addr >= KSTACK_END ||
         (virt_addr - KSTACK_FIRST) % KSTACK_SPAN != PAGE_SIZE)) {
        return -3;
    }
    if (!frames || page_count == 0U || dir_idx >= PAGE_ENTRIES ||
        virt_addr < PAGE_SIZE ||
        (virt_addr & (PAGE_SIZE - 1U)) != 0U ||
        page_count > PAGE_ENTRIES - table_idx) {
        return -2;
    }

    const uint32_t page_flags =
        VMM_PAGE_PRESENT | (flags & (VMM_PAGE_RW | VMM_PAGE_USER));

    vmm_map_target_t targets[VMM_MAX_MAP_TARGETS];

    uint32_t prepared = 0U;

    const uintptr_t irq_flags = irq_guard_enter();

    /* Reject invalid input before acquiring or publishing any resources. */
    for (uint32_t page = 0U; page < page_count; ++page) {
        if ((frames[page] & (PAGE_SIZE - 1U)) != 0U) {
            irq_guard_leave(irq_flags);
            return -2;
        }
        if (pmm_is_user_frame(frames[page])) {
            irq_guard_leave(irq_flags);
            return -4;
        }
    }

    /*
     * Preserve the existing USER mapping semantics: user mappings affect only
     * the kernel directory when requested through this interface.
     */
    uint32_t target_count = 1U;

    if ((flags & VMM_PAGE_USER) == 0U)
    {
	if (address_space_count > VMM_MAX_ADDRESS_SPACES)
	{
	    irq_guard_leave(irq_flags);
	    return -1;
	}
    target_count += address_space_count;
    }

    KASSERT(target_count > 0U);
    KASSERT(target_count <= VMM_MAX_MAP_TARGETS);

    /* Global supervisor updates must never overwrite private user PTEs. */
    for (uint32_t i = 1U; i < target_count; ++i) {
        uint32_t *table = x86_paging_table(
            x86_paging_directory(address_spaces[i - 1U]), dir_idx);
        if (table != 0) {
            for (uint32_t page = 0U; page < page_count; ++page) {
                if ((table[table_idx + page] & (VMM_PAGE_PRESENT | VMM_PAGE_USER)) ==
                    (VMM_PAGE_PRESENT | VMM_PAGE_USER)) {
                    irq_guard_leave(irq_flags);
                    return -4;
                }
            }
        }
    }

    const uint32_t free_before = pmm_free_frame_count();

    /* Phase 1: prepare every target. No existing PDE or PTE is modified here. */
    for (uint32_t i = 0U; i < target_count; i++)
    {
	uint32_t *directory;

	if (i == 0U)
	{
	    directory = page_directory;
	} else {
	    directory = x86_paging_directory(address_spaces[i - 1U]);
	}

	if (vmm_prepare_map_target(&targets[i], directory, dir_idx) != 0)
	{
	    vmm_abort_map_targets(targets, prepared);
	    KASSERT(pmm_free_frame_count() == free_before);
	    irq_guard_leave(irq_flags);
	    return -1;
	}

	prepared++;
    }

    KASSERT(prepared == target_count);

    /* Validate all prepared targets before touching any existing PDE or PTE. */
    for (uint32_t i = 0U; i < prepared; ++i) {
        const vmm_map_target_t *target = &targets[i];

        KASSERT(target->directory != 0);
        KASSERT(target->table != 0);
        if (target->new_table_frame != 0U) {
            KASSERT(pmm_is_table_frame(target->new_table_frame));
            KASSERT((uintptr_t)target->table == target->new_table_frame);
        }
    }

    /* Phase 2: publish; no allocation or fallible operation remains. */
    for (uint32_t i = 0U; i < prepared; ++i) {
        vmm_map_target_t *target = &targets[i];

        for (uint32_t page = 0U; page < page_count; ++page) {
            target->table[table_idx + page] =
                (frames[page] & PAGE_FRAME_MASK) | page_flags;
        }

        if (target->new_table_frame != 0U) {
            target->directory[dir_idx] =
                (target->new_table_frame & PAGE_FRAME_MASK) |
                VMM_PAGE_PRESENT | VMM_PAGE_RW;
        }
        if ((flags & VMM_PAGE_USER) != 0U) {
            target->directory[dir_idx] |= VMM_PAGE_USER;
        }
    }

    if (vmm_enabled) {
        x86_tlb_invalidate_range(virt_addr, page_count);
    }

    irq_guard_leave(irq_flags);
    return 0;
}

int vmm_map_pages(uintptr_t virt_addr, const uint32_t *frames,
                  uint32_t page_count, uint32_t flags)
{
    return vmm_map_pages_internal(virt_addr, frames, page_count, flags, 0U);
}

int vmm_map_page(uintptr_t virt_addr, uintptr_t phys_addr, uint32_t flags)
{
    if (x86_paging_directory_index(virt_addr) == VMM_TEMP_DIR_INDEX) {
        return -3;
    }
    if ((phys_addr & (PAGE_SIZE - 1U)) != 0U) {
        return -2;
    }

    const uint32_t frame = (uint32_t)phys_addr;
    return vmm_map_pages(virt_addr, &frame, 1U, flags);
}

/* Desfaz o mapeamento de uma página virtual no Kernel e propaga a remoção para os espaços ativos */
static int vmm_unmap_page_internal(uintptr_t virt_addr, uint8_t stack_mapping)
{
    uint32_t flags = 0U;
    int kernel_result;

    if (x86_paging_directory_index(virt_addr) == VMM_TEMP_DIR_INDEX &&
        (!stack_mapping || virt_addr < KSTACK_FIRST + PAGE_SIZE ||
         virt_addr >= KSTACK_END ||
         (virt_addr - KSTACK_FIRST) % KSTACK_SPAN != PAGE_SIZE)) return -3;
    if ((virt_addr & (PAGE_SIZE - 1U)) != 0U) return -2;

    const uintptr_t irq = irq_guard_enter();
    (void)vmm_get_page_flags_in_directory(page_directory, virt_addr, &flags);

    /* A kernel-only USER mapping does not affect private address spaces. */
    if ((flags & VMM_PAGE_USER) == 0U) {
        const uint32_t idx = x86_paging_directory_index(virt_addr);
        const uint32_t slot = x86_paging_table_index(virt_addr);
        for (uint32_t i = 0U; i < address_space_count; ++i) {
            uint32_t *table = x86_paging_table(
                x86_paging_directory(address_spaces[i]), idx);
            if (table != 0 &&
                (table[slot] & (VMM_PAGE_PRESENT | VMM_PAGE_USER)) ==
                (VMM_PAGE_PRESENT | VMM_PAGE_USER)) {
                irq_guard_leave(irq);
                return -4;
            }
        }
    }

    kernel_result = vmm_unmap_page_in_directory(page_directory, virt_addr);
    if (kernel_result == 0 && (flags & VMM_PAGE_USER) == 0U) {
        for (uint32_t i = 0U; i < address_space_count; ++i) {
            uint32_t *directory = x86_paging_directory(address_spaces[i]);
            (void)vmm_unmap_page_in_directory(directory, virt_addr);
        }
    }
    irq_guard_leave(irq);
    return kernel_result;
}

int vmm_unmap_page(uintptr_t virt_addr)
{
    return vmm_unmap_page_internal(virt_addr, 0U);
}

static uintptr_t kstack_base(uint32_t slot)
{
    return KSTACK_FIRST + (uintptr_t)slot * KSTACK_SPAN + PAGE_SIZE;
}

/* Verify raw effective permissions and physical identity in every root. */
static void kstack_verify_root(uint32_t *root, uintptr_t base, uint32_t frame)
{
    uint32_t flags = 0U;
    KASSERT(x86_paging_table(root, VMM_TEMP_DIR_INDEX) != 0);
    KASSERT(vmm_get_page_flags_in_directory(root, base - PAGE_SIZE, &flags) != 0);
    KASSERT(vmm_translate_in_directory(root, base - PAGE_SIZE) == 0U);
    if (frame == 0U) {
        KASSERT(vmm_get_page_flags_in_directory(root, base, &flags) != 0);
        KASSERT(vmm_translate_in_directory(root, base) == 0U);
    } else {
        KASSERT(vmm_translate_in_directory(root, base) == frame);
        int result = vmm_get_page_flags_in_directory(root, base, &flags);
        KASSERT(result == 0 && flags == (VMM_PAGE_PRESENT | VMM_PAGE_RW));
    }
}

static void kstack_verify_all(uintptr_t base, uint32_t frame)
{
    kstack_verify_root(page_directory, base, frame);
    for (uint32_t i = 0U; i < address_space_count; ++i)
        kstack_verify_root(x86_paging_directory(address_spaces[i]), base, frame);
}

void *vmm_alloc_kernel_stack(void)
{
    const uintptr_t irq = irq_guard_enter();
    if (!vmm_enabled || !temp_window_ready) {
        irq_guard_leave(irq);
        return 0;
    }
    uint32_t slot = 0U;
    while (slot < KSTACK_SLOTS && kernel_stack_frames[slot] != 0U) ++slot;
    if (slot == KSTACK_SLOTS) {
        irq_guard_leave(irq);
        return 0;
    }
    const uintptr_t base = kstack_base(slot);
    kstack_verify_all(base, 0U);
    const uint32_t before = pmm_free_frame_count();
    uint32_t frame = pmm_alloc_frame();
    if (frame == 0U) {
        irq_guard_leave(irq);
        return 0;
    }
    if (vmm_zero_phys(frame, PAGE_SIZE) != 0 ||
        vmm_map_pages_internal(base, &frame, 1U, VMM_PAGE_RW, 1U) != 0) {
        pmm_free_frame(frame);
        kstack_verify_all(base, 0U);
        KASSERT(pmm_free_frame_count() == before);
        irq_guard_leave(irq);
        return 0;
    }
    kernel_stack_frames[slot] = frame;
    kstack_verify_all(base, frame);
    /* All roots already contain the pinned reserved PDE. */
    KASSERT(pmm_free_frame_count() == before - 1U);
    irq_guard_leave(irq);
    return (void *)base;
}

int vmm_free_kernel_stack(void *stack)
{
    const uintptr_t base = (uintptr_t)stack;
    const uintptr_t irq = irq_guard_enter();
    if (base < KSTACK_FIRST + PAGE_SIZE || base >= KSTACK_END ||
        (base - KSTACK_FIRST) % KSTACK_SPAN != PAGE_SIZE ||
        ((uintptr_t)&base >= base && (uintptr_t)&base < base + PAGE_SIZE)) {
        irq_guard_leave(irq);
        return -1;
    }
    uint32_t slot = (uint32_t)((base - KSTACK_FIRST) / KSTACK_SPAN);
    uint32_t frame = kernel_stack_frames[slot];
    if (frame == 0U) {
        irq_guard_leave(irq);
        return -1;
    }
    kstack_verify_all(base, frame);
    const uint32_t before = pmm_free_frame_count();
    int result = vmm_unmap_page_internal(base, 1U);
    KASSERT(result == 0);
    kstack_verify_all(base, 0U);
    kernel_stack_frames[slot] = 0U;
    pmm_free_frame(frame);
    KASSERT(pmm_free_frame_count() == before + 1U);
    irq_guard_leave(irq);
    return 0;
}

uint8_t vmm_is_kernel_stack_guard(uintptr_t address)
{
    if (address < KSTACK_FIRST || address >= KSTACK_END ||
        (address - KSTACK_FIRST) % KSTACK_SPAN >= PAGE_SIZE) return 0U;
    const uintptr_t irq = irq_guard_enter();
    uint8_t live = kernel_stack_frames[(address - KSTACK_FIRST) / KSTACK_SPAN] != 0U;
    irq_guard_leave(irq);
    return live;
}

/* Retorna 1 se o endereço virtual especificado estiver mapeado no CR3 atual */
uint8_t vmm_is_mapped(uintptr_t virt_addr) {
    return (uint8_t)(vmm_translate(virt_addr) != 0U);
}

/* Traduz o endereço virtual para físico no espaço de endereçamento atualmente carregado na CPU */
uintptr_t vmm_translate(uintptr_t virt_addr) {
    uint32_t *directory;

    if (!vmm_enabled) {
        directory = page_directory;
    } else {
        directory =
            x86_paging_directory(x86_paging_read_root());
    }

    return vmm_translate_in_directory(
        directory,
        virt_addr
    );
}

/* Obtém as flags da página no espaço de endereçamento atualmente ativo na CPU */
int vmm_get_page_flags(
    uintptr_t virt_addr,
    uint32_t *flags_out
) {
    uint32_t *directory;

    if (!vmm_enabled) {
        directory = page_directory;
    } else {
        directory =
            x86_paging_directory(x86_paging_read_root());
    }

    return vmm_get_page_flags_in_directory(
        directory,
        virt_addr,
        flags_out
    );
}

/*
 * Ring 0 diagnostic only. Borrow all page-table frames, leaving exactly
 * one available, so global mapping preparation fails on a later target.
 * The allocated frames themselves hold the temporary list; no heap or
 * large stack buffer is needed. Page-table frames are identity mapped.
 *
 * The caller must keep interrupts disabled and run without user spaces
 * other than the two synthetic directories created by the test.
 */
static void vmm_test_prepare_oom(uintptr_t va, const uint32_t *frames, uint32_t count)
{
    const uint32_t initial = pmm_free_frame_count();
    uint32_t held = 0U;
    uint32_t borrowed;

    while ((borrowed = pmm_alloc_table_frame()) != 0U) {
        uint32_t flags = 0U;
        int result = vmm_get_page_flags_in_directory(
            page_directory, borrowed, &flags);
        KASSERT(result == 0);
        KASSERT((flags & VMM_PAGE_RW) != 0U);
        KASSERT(vmm_translate_in_directory(page_directory, borrowed) == borrowed);
        KASSERT(pmm_is_table_frame(borrowed));

        *(uint32_t *)(uintptr_t)borrowed = held;
        held = borrowed;
    }

    /* At least three frames were available in the successful test. */
    KASSERT(held != 0U);
    uint32_t available = held;
    held = *(uint32_t *)(uintptr_t)held;
    pmm_free_table_frame(available);
    KASSERT(!pmm_is_table_frame(available));

    const uint32_t before = pmm_free_frame_count();
    int result = vmm_map_pages(va, frames, count, VMM_PAGE_RW);
    KASSERT(result == -1);
    KASSERT(pmm_free_frame_count() == before);
    KASSERT(!pmm_is_table_frame(available));

    while (held != 0U) {
        borrowed = held;
        held = *(uint32_t *)(uintptr_t)borrowed;
        KASSERT(pmm_is_table_frame(borrowed));
        pmm_free_table_frame(borrowed);
    }
    KASSERT(pmm_free_frame_count() == initial);
}

/*
 * Verify global mapping, replacement, and rollback after real page-table
 * pool exhaustion. Only run this explicit diagnostic from the idle
 * kernel shell, preferably in QEMU. No user task is run during the test.
 */
int vmm_test_transaction(void)
{
    const uintptr_t va = 0x04000000U;
    const uint32_t idx = x86_paging_directory_index(va);
    const uint32_t slot = x86_paging_table_index(va);
    const uintptr_t irq = irq_guard_enter();

    if (!vmm_enabled || address_space_count != 0U ||
        x86_paging_read_root() != vmm_kernel_root() ||
        x86_paging_table(page_directory, idx) != 0) {
        irq_guard_leave(irq);
        return -1;
    }

    const uint32_t initial = pmm_free_frame_count();
    vmm_space_t a = VMM_SPACE_NONE, b = VMM_SPACE_NONE;
    uint32_t frame = 0U, replacement = 0U;
    int status = -1;

    a = vmm_create_address_space();
    if (a == VMM_SPACE_NONE) goto cleanup;
    b = vmm_create_address_space();
    if (b == VMM_SPACE_NONE) goto cleanup;
    frame = pmm_alloc_frame_above(ARCH_MM_BOOTSTRAP_IDENTITY_END);
    if (frame == 0U) goto cleanup;
    replacement = pmm_alloc_frame_above(ARCH_MM_BOOTSTRAP_IDENTITY_END);
    if (replacement == 0U) goto cleanup;

    KASSERT(address_space_count == 2U);
    vmm_space_t spaces[] = {vmm_kernel_space(), a, b};
    uint32_t *directories[] = {
        page_directory,
        x86_paging_directory(x86_root_from_space(a)),
        x86_paging_directory(x86_root_from_space(b))
    };
    const uint32_t before = pmm_free_frame_count();
    const uint32_t frames[] = {frame, replacement};
    const uint32_t reversed[] = {replacement, frame};
    const uint32_t invalid[] = {frame, replacement + 1U};
    int invalid_result = vmm_map_pages(va, invalid, 2U, VMM_PAGE_RW);
    KASSERT(invalid_result == -2);
    invalid_result = vmm_map_pages(va + (PAGE_ENTRIES - 1U) * PAGE_SIZE,
                                   frames, 2U, VMM_PAGE_RW);
    KASSERT(invalid_result == -2);
    KASSERT(pmm_free_frame_count() == before);
    for (uint32_t i = 0U; i < 3U; ++i) {
        KASSERT(directories[i][idx] == 0U);
    }
    int result = vmm_map_pages(va, frames, 2U, VMM_PAGE_RW);
    if (result != 0) {
        for (uint32_t i = 0U; i < 3U; ++i) {
            KASSERT(directories[i][idx] == 0U);
        }
        KASSERT(pmm_free_frame_count() == before);
        goto cleanup;
    }

    KASSERT(before >= 3U);
    KASSERT(pmm_free_frame_count() == before - 3U);
    const uint32_t mapped = pmm_free_frame_count();

    for (uint32_t i = 0U; i < 3U; ++i) {
        for (uint32_t page = 0U; page < 2U; ++page) {
            uintptr_t addr = va + (uintptr_t)page * PAGE_SIZE;
            uint32_t flags = 0U;
            KASSERT(vmm_translate_address_space(spaces[i], addr) == frames[page]);
            result = vmm_get_page_flags_address_space(spaces[i], addr, &flags);
            KASSERT(result == 0);
            KASSERT(flags == (VMM_PAGE_PRESENT | VMM_PAGE_RW));
        }
        KASSERT(pmm_is_table_frame(directories[i][idx] & PAGE_FRAME_MASK));
    }

    /* Replacing a mapping must neither allocate nor free an existing table. */
    result = vmm_map_pages(va, reversed, 2U, 0U);
    KASSERT(result == 0);
    KASSERT(pmm_free_frame_count() == mapped);

    for (uint32_t i = 0U; i < 3U; ++i) {
        for (uint32_t page = 0U; page < 2U; ++page) {
            uintptr_t addr = va + (uintptr_t)page * PAGE_SIZE;
            uint32_t flags = 0U;
            KASSERT(vmm_translate_address_space(spaces[i], addr) == reversed[page]);
            result = vmm_get_page_flags_address_space(spaces[i], addr, &flags);
            KASSERT(result == 0);
            KASSERT(flags == VMM_PAGE_PRESENT);
        }
    }

    result = vmm_unmap_page(va);
    KASSERT(result == 0);
    KASSERT(pmm_free_frame_count() == mapped);
    result = vmm_unmap_page(va + PAGE_SIZE);
    KASSERT(result == 0);
    for (uint32_t i = 0U; i < 3U; ++i) {
        KASSERT(vmm_translate_address_space(spaces[i], va) == 0U);
        KASSERT(directories[i][idx] == 0U);
    }
    KASSERT(pmm_free_frame_count() == before);

    /* OOM on the second target; the first prepared table must be reclaimed. */
    vmm_test_prepare_oom(va, frames, 2U);
    for (uint32_t i = 0U; i < 3U; ++i) {
        KASSERT(directories[i][idx] == 0U);
        KASSERT(vmm_translate_address_space(spaces[i], va) == 0U);
    }

    /* Seed only the kernel directory, then fail on the third target.
     * The pre-existing read-only PTE and PDE must remain unchanged. */
    result = vmm_map_page_in_directory(page_directory, va, frame, 0U);
    KASSERT(result == 0);
    const uint32_t old_pde = page_directory[idx];
    uint32_t *table = x86_paging_table(page_directory, idx);
    KASSERT(table != 0);
    const uint32_t old_pte = table[slot];

    vmm_test_prepare_oom(va, reversed, 2U);
    KASSERT(page_directory[idx] == old_pde);
    KASSERT(table[slot] == old_pte);
    KASSERT(table[slot + 1U] == 0U);
    KASSERT(vmm_translate_address_space(spaces[0], va) == frame);

    for (uint32_t i = 1U; i < 3U; ++i) {
        KASSERT(directories[i][idx] == 0U);
        KASSERT(vmm_translate_address_space(spaces[i], va) == 0U);
    }

    result = vmm_unmap_page_in_directory(page_directory, va);
    KASSERT(result == 0);
    KASSERT(page_directory[idx] == 0U);
    KASSERT(pmm_free_frame_count() == before);

    status = 0;

cleanup:
    if (replacement != 0U) pmm_free_frame(replacement);
    if (frame != 0U) pmm_free_frame(frame);
    if (b != VMM_SPACE_NONE) vmm_destroy_address_space(b);
    if (a != VMM_SPACE_NONE) vmm_destroy_address_space(a);

    KASSERT(address_space_count == 0U);
    KASSERT(pmm_free_frame_count() == initial);
    irq_guard_leave(irq);
    return status;
}

/*
 * Exercise constructor rollback using real exhaustion of the table-frame pool.
 * Borrow only table frames whose identity mappings are writable. No heap use.
 */
static int vmm_test_create_oom(void)
{
    const uint32_t initial = pmm_free_frame_count();
    uint32_t held = 0U;
    uint32_t count = 0U;
    uint32_t frame;
    int status = -1;

    while ((frame = pmm_alloc_table_frame()) != 0U) {
        uint32_t flags = 0U;
        int result = vmm_get_page_flags_in_directory(page_directory, frame, &flags);
        KASSERT(result == 0);
        KASSERT((flags & VMM_PAGE_RW) != 0U);
        KASSERT(vmm_translate_in_directory(page_directory, frame) == frame);
        *(uint32_t *)(uintptr_t)frame = held;
        held = frame;
        ++count;
    }

    const uint32_t exhausted = pmm_free_frame_count();
    vmm_space_t failed = vmm_create_address_space();
    KASSERT(failed == VMM_SPACE_NONE);
    KASSERT(address_space_count == 0U);
    KASSERT(pmm_free_frame_count() == exhausted);

    /* Directory + one table fit; the next table must fail. */
    if (count >= 2U) {
        for (uint32_t i = 0U; i < 2U; ++i) {
            frame = held;
            held = *(uint32_t *)(uintptr_t)frame;
            pmm_free_table_frame(frame);
        }
        const uint32_t before = pmm_free_frame_count();
        failed = vmm_create_address_space();
        KASSERT(failed == VMM_SPACE_NONE);
        KASSERT(address_space_count == 0U);
        KASSERT(pmm_free_frame_count() == before);
        status = 0;
    }

    while (held != 0U) {
        frame = held;
        held = *(uint32_t *)(uintptr_t)frame;
        KASSERT(pmm_is_table_frame(frame));
        pmm_free_table_frame(frame);
    }
    KASSERT(pmm_free_frame_count() == initial);
    return status;
}

/*
 * Ring-0 diagnostic, only on the idle kernel directory. Verify registration,
 * private user data, active-directory teardown, rejected invalid destruction,
 * real OOM rollback, registry saturation and recovery.
 */
int vmm_test_lifecycle(void)
{
    const uintptr_t irq = irq_guard_enter();
    if (!vmm_enabled || address_space_count != 0U ||
        x86_paging_read_root() != vmm_kernel_root()) {
        irq_guard_leave(irq);
        return -1;
    }

    const uint32_t initial = pmm_free_frame_count();
    vmm_space_t dirs[VMM_MAX_ADDRESS_SPACES] = {VMM_SPACE_NONE};
    uint32_t unregistered = 0U, data = 0U, count = 0U;
    int status = -1;

    /* An allocated table frame is not necessarily a registered CR3. */
    unregistered = pmm_alloc_table_frame();
    if (unregistered == 0U) goto cleanup;
    mem_zero_u32((uint32_t *)(uintptr_t)unregistered, PAGE_ENTRIES);
    const uint32_t before_invalid = pmm_free_frame_count();
    KASSERT(!vmm_space_is_private(VMM_SPACE_NONE));
    KASSERT(!vmm_space_is_private(vmm_kernel_space()));
    KASSERT(!vmm_space_is_private(x86_space_from_root(unregistered)));
    vmm_destroy_address_space(VMM_SPACE_NONE);
    vmm_destroy_address_space(vmm_kernel_space());
    vmm_destroy_address_space(x86_space_from_root(unregistered));
    KASSERT(pmm_free_frame_count() == before_invalid);
    KASSERT(pmm_is_table_frame(unregistered));
    KASSERT(address_space_count == 0U);
    pmm_free_table_frame(unregistered);
    unregistered = 0U;

    dirs[0] = vmm_create_address_space();
    if (dirs[0] == VMM_SPACE_NONE) goto cleanup;
    count = 1U;
    KASSERT(vmm_space_is_private(dirs[0]));
    /* An opaque handle must be canonical; tag bits must not select a live space. */
    const vmm_space_t malformed =
        x86_space_from_root(x86_root_from_space(dirs[0]) | 1U);
    const uint32_t before_malformed = pmm_free_frame_count();
    KASSERT(!vmm_space_is_private(malformed));
    vmm_destroy_address_space(malformed);
    KASSERT(vmm_space_is_private(dirs[0]));
    KASSERT(pmm_free_frame_count() == before_malformed);
    data = pmm_alloc_frame_above(ARCH_MM_BOOTSTRAP_IDENTITY_END);
    if (data == 0U) goto cleanup;
    int result = vmm_map_user_page(dirs[0], 0x04000000U, data, VMM_PAGE_RW);
    if (result != 0) goto cleanup;
    KASSERT(vmm_translate_address_space(dirs[0], 0x04000000U) == data);
    KASSERT(vmm_translate_address_space(malformed, 0x04000000U) == 0U);
    uint32_t invalid_flags = 0U;
    KASSERT(vmm_get_page_flags_address_space(malformed, 0x04000000U, &invalid_flags) != 0);
    data = 0U; /* Now owned by the registered private mapping. */
    vmm_space_t retired = dirs[0];
    vmm_switch_address_space(retired);
    KASSERT(vmm_current_space() == retired);
    vmm_destroy_address_space(retired);
    dirs[0] = VMM_SPACE_NONE;
    count = 0U;
    KASSERT(x86_paging_read_root() == vmm_kernel_root());
    KASSERT(address_space_count == 0U);
    KASSERT(pmm_free_frame_count() == initial);

    /* A second destroy must not read or free a retired directory. */
    KASSERT(!vmm_space_is_private(retired));
    vmm_destroy_address_space(retired);
    KASSERT(pmm_free_frame_count() == initial);

    if (vmm_test_create_oom() != 0) goto cleanup;

    /* Fill the address-space registry; a rejected create must not allocate. */
    while (count < VMM_MAX_ADDRESS_SPACES) {
        dirs[count] = vmm_create_address_space();
        if (dirs[count] == VMM_SPACE_NONE) goto cleanup;
        ++count;
    }
    KASSERT(address_space_count == VMM_MAX_ADDRESS_SPACES);
    const uint32_t full = pmm_free_frame_count();
    vmm_space_t rejected = vmm_create_address_space();
    KASSERT(rejected == VMM_SPACE_NONE);
    KASSERT(pmm_free_frame_count() == full);

    /* Remove a middle slot, then verify the capacity can be reused. */
    const uint32_t middle = VMM_MAX_ADDRESS_SPACES / 2U;
    vmm_destroy_address_space(dirs[middle]);
    dirs[middle] = VMM_SPACE_NONE;
    KASSERT(address_space_count == VMM_MAX_ADDRESS_SPACES - 1U);
    dirs[middle] = vmm_create_address_space();
    KASSERT(dirs[middle] != VMM_SPACE_NONE);
    KASSERT(address_space_count == VMM_MAX_ADDRESS_SPACES);
    KASSERT(pmm_free_frame_count() == full);
    status = 0;

cleanup:
    if (data != 0U) pmm_free_frame(data);
    if (unregistered != 0U) pmm_free_table_frame(unregistered);
    while (count != 0U) {
        --count;
        if (dirs[count] != VMM_SPACE_NONE) vmm_destroy_address_space(dirs[count]);
    }
    KASSERT(address_space_count == 0U);
    KASSERT(pmm_free_frame_count() == initial);
    KASSERT(x86_paging_read_root() == vmm_kernel_root());
    irq_guard_leave(irq);
    return status;
}

/* Force private-page table OOM and verify that the failed claim is canceled. */
static void vmm_test_user_map_oom(vmm_space_t space, uint32_t data)
{
    const uint32_t initial = pmm_free_frame_count();
    uint32_t held = 0U, frame;
    while ((frame = pmm_alloc_table_frame()) != 0U) {
        uint32_t flags = 0U;
        int result = vmm_get_page_flags_in_directory(page_directory, frame, &flags);
        KASSERT(result == 0);
        KASSERT((flags & VMM_PAGE_RW) != 0U);
        KASSERT(vmm_translate_in_directory(page_directory, frame) == frame);
        *(uint32_t *)(uintptr_t)frame = held;
        held = frame;
    }

    const uint32_t before = pmm_free_frame_count();
    int result = vmm_map_user_page(space, 0x08000000U, data, VMM_PAGE_RW);
    KASSERT(result == -1);
    KASSERT(!pmm_is_user_frame(data));
    KASSERT(vmm_translate_address_space(space, 0x08000000U) == 0U);
    KASSERT(pmm_free_frame_count() == before);

    while (held != 0U) {
        frame = held;
        held = *(uint32_t *)(uintptr_t)frame;
        pmm_free_table_frame(frame);
    }
    KASSERT(pmm_free_frame_count() == initial);
}

/* Exercise the exclusive physical frame contract without executing tasks. */
int vmm_test_ownership(void)
{
    const uintptr_t irq = irq_guard_enter();
    if (!vmm_enabled || address_space_count != 0U ||
        x86_paging_read_root() != vmm_kernel_root() ||
        vmm_translate_in_directory(page_directory, 0x04000000U) != 0U ||
        x86_paging_table(page_directory,
            x86_paging_directory_index(0x08000000U)) != 0) {
        irq_guard_leave(irq);
        return -1;
    }

    const uint32_t initial = pmm_free_frame_count();
    vmm_space_t a = VMM_SPACE_NONE, b = VMM_SPACE_NONE;
    uint32_t frame = 0U, spare = 0U;
    const uintptr_t va = 0x04000000U;
    int status = -1;

    a = vmm_create_address_space();
    if (a == VMM_SPACE_NONE) goto cleanup;
    b = vmm_create_address_space();
    if (b == VMM_SPACE_NONE) goto cleanup;
    frame = pmm_alloc_frame_above(ARCH_MM_BOOTSTRAP_IDENTITY_END);
    if (frame == 0U) goto cleanup;
    spare = pmm_alloc_frame_above(ARCH_MM_BOOTSTRAP_IDENTITY_END);
    if (spare == 0U) goto cleanup;

    const uint32_t before = pmm_free_frame_count();
    int result = vmm_map_user_page(a, va, 0U, VMM_PAGE_RW);
    KASSERT(result == -4);
    result = vmm_map_user_page(a, va, x86_root_from_space(a), VMM_PAGE_RW);
    KASSERT(result == -4);
    KASSERT(pmm_free_frame_count() == before);

    result = vmm_map_user_page(a, va, frame, VMM_PAGE_RW);
    if (result != 0) goto cleanup;
    const uint32_t owned = frame;
    frame = 0U; /* Ownership transferred to the PTE. */
    KASSERT(pmm_is_user_frame(owned));

    const uint32_t mapped = pmm_free_frame_count();
    result = vmm_map_user_page(b, va, owned, VMM_PAGE_RW);
    KASSERT(result == -4);
    result = vmm_map_user_page(a, va + PAGE_SIZE, owned, VMM_PAGE_RW);
    KASSERT(result == -4);
    pmm_free_frame(owned);
    KASSERT(pmm_is_user_frame(owned));
    KASSERT(pmm_free_frame_count() == mapped);

    result = vmm_map_page(va, spare, VMM_PAGE_RW);
    KASSERT(result == -4);
    result = vmm_map_page(va + PAGE_SIZE, owned, VMM_PAGE_RW);
    KASSERT(result == -4);
    result = vmm_unmap_page(va);
    KASSERT(result == -4);
    KASSERT(vmm_translate_address_space(a, va) == owned);
    KASSERT(vmm_translate_address_space(b, va) == 0U);
    KASSERT(pmm_free_frame_count() == mapped);

    vmm_test_user_map_oom(b, spare);
    KASSERT(!pmm_is_user_frame(spare));
    status = 0;

cleanup:
    if (spare != 0U) pmm_free_frame(spare);
    if (frame != 0U) pmm_free_frame(frame);
    if (b != VMM_SPACE_NONE) vmm_destroy_address_space(b);
    if (a != VMM_SPACE_NONE) vmm_destroy_address_space(a);
    KASSERT(address_space_count == 0U);
    KASSERT(pmm_free_frame_count() == initial);
    irq_guard_leave(irq);
    return status;
}

int vmm_test_clone(void)
{
    const uintptr_t irq = irq_guard_enter();
    /* Two source pages across a PDE boundary, with an unrelated owned page. */
    const uintptr_t va = 0x047FF000U;
    const uintptr_t end = va + 2U * PAGE_SIZE;
    const uintptr_t other_va = va - PAGE_SIZE;
    if (!vmm_enabled || !temp_window_ready || address_space_count != 0U ||
        x86_paging_read_root() != vmm_kernel_root() ||
        x86_paging_table(page_directory, x86_paging_directory_index(va)) != 0 ||
        x86_paging_table(page_directory, x86_paging_directory_index(va + PAGE_SIZE)) != 0) {
        irq_guard_leave(irq);
        return -1;
    }

    const uint32_t initial = pmm_free_frame_count();
    uint32_t source[2] = {0U, 0U}, mapped = 0U;
    vmm_space_t target = VMM_SPACE_NONE;
    uint32_t other = 0U, reserve[2] = {0U, 0U};
    uint32_t owned_other = 0U, held = 0U;
    const uint32_t pattern[2] = {0xC0DEC001U, 0xC0DEC002U};
    uint32_t pde[2], pte[2];
    int status = -1;

    for (uint32_t i = 0U; i < 2U; ++i) {
        source[i] = pmm_alloc_frame();
        if (source[i] == 0U) goto cleanup;
        if (vmm_zero_phys(source[i], PAGE_SIZE) != 0 ||
            vmm_copy_to_phys(source[i], &pattern[i], sizeof(uint32_t)) != 0 ||
            vmm_copy_to_phys(source[i] + PAGE_SIZE - sizeof(uint32_t),
                             &pattern[i], sizeof(uint32_t)) != 0) goto cleanup;
        if (vmm_map_page(va + i * PAGE_SIZE, source[i],
                         VMM_PAGE_USER | VMM_PAGE_RW) != 0) goto cleanup;
        ++mapped;
    }

    target = vmm_create_address_space();
    if (target == VMM_SPACE_NONE) goto cleanup;
    other = pmm_alloc_frame();
    if (other == 0U) goto cleanup;
    if (vmm_map_user_page(target, other_va, other, VMM_PAGE_RW) != 0) goto cleanup;
    owned_other = other;
    other = 0U;

    uint32_t *directory = x86_paging_directory(x86_root_from_space(target));
    KASSERT(directory != 0);
    for (uint32_t i = 0U; i < 2U; ++i) {
        uintptr_t addr = va + i * PAGE_SIZE;
        pde[i] = directory[x86_paging_directory_index(addr)];
        uint32_t *table = x86_paging_table(directory, x86_paging_directory_index(addr));
        KASSERT(table != 0);
        pte[i] = table[x86_paging_table_index(addr)];
    }
    const uint32_t before = pmm_free_frame_count();

    /* Invalid range includes an existing private mapping; no partial edits. */
    int result = vmm_clone_user_range(target, other_va, end, VMM_PAGE_RW);
    KASSERT(result == -3);
    KASSERT(pmm_free_frame_count() == before);

    /* Reserve two directly accessible frames, then exhaust all other RAM. */
    for (uint32_t i = 0U; i < 2U; ++i) {
        reserve[i] = pmm_alloc_table_frame();
        if (reserve[i] == 0U) goto cleanup;
    }
    held = mm_test_hold_free_frames();

    /* No journal frame available. */
    result = vmm_clone_user_range(target, va, end, VMM_PAGE_RW);
    KASSERT(result == -4);
    KASSERT(pmm_free_frame_count() == 0U);

    /* One journal and one private frame fit. The second data allocation
     * must fail after the first copy and claim, not before preparation. */
    for (uint32_t i = 0U; i < 2U; ++i) {
        pmm_free_table_frame(reserve[i]);
        reserve[i] = 0U;
    }
    KASSERT(pmm_free_frame_count() == 2U);
    result = vmm_clone_user_range(target, va, end, VMM_PAGE_RW);
    KASSERT(result == -4);
    KASSERT(pmm_free_frame_count() == 2U);
    for (uint32_t i = 0U; i < 2U; ++i) {
        uintptr_t addr = va + i * PAGE_SIZE;
        KASSERT(directory[x86_paging_directory_index(addr)] == pde[i]);
        uint32_t *table = x86_paging_table(directory, x86_paging_directory_index(addr));
        KASSERT(table != 0);
        KASSERT(table[x86_paging_table_index(addr)] == pte[i]);
        KASSERT(!pmm_is_user_frame(source[i]));
    }
    KASSERT(vmm_translate_address_space(target, other_va) == owned_other);
    KASSERT(pmm_is_user_frame(owned_other));
    mm_test_release_held_frames(held);
    held = 0U;
    KASSERT(pmm_free_frame_count() == before);

    /* Retry on the same destination: both pages become private and read-only. */
    result = vmm_clone_user_range(target, va, end, 0U);
    KASSERT(result == 0);
    KASSERT(pmm_free_frame_count() == before - 2U);
    uint32_t clones[2];
    for (uint32_t i = 0U; i < 2U; ++i) {
        uintptr_t addr = va + i * PAGE_SIZE;
        uint32_t flags = 0U, first = 0U, last = 0U;
        clones[i] = (uint32_t)vmm_translate_address_space(target, addr);
        KASSERT(clones[i] != 0U && clones[i] != source[i]);
        KASSERT(pmm_is_user_frame(clones[i]));
        result = vmm_get_page_flags_address_space(target, addr, &flags);
        KASSERT(result == 0 && flags == (VMM_PAGE_PRESENT | VMM_PAGE_USER));
        result = vmm_copy_from_phys(&first, clones[i], sizeof(first));
        KASSERT(result == 0 && first == pattern[i]);
        result = vmm_copy_from_phys(&last, clones[i] + PAGE_SIZE - sizeof(last), sizeof(last));
        KASSERT(result == 0 && last == pattern[i]);
        KASSERT(vmm_translate_in_directory(page_directory, addr) == source[i]);
    }
    KASSERT(clones[0] != clones[1]);
    KASSERT(vmm_translate_address_space(target, other_va) == owned_other);
    result = vmm_clone_user_range(target, va, end, VMM_PAGE_RW);
    KASSERT(result == -3);
    KASSERT(pmm_free_frame_count() == before - 2U);
    status = 0;

cleanup:
    if (held != 0U) mm_test_release_held_frames(held);
    for (uint32_t i = 0U; i < 2U; ++i) {
        if (reserve[i] != 0U) pmm_free_table_frame(reserve[i]);
    }
    if (other != 0U) pmm_free_frame(other);
    if (target != VMM_SPACE_NONE) vmm_destroy_address_space(target);
    while (mapped != 0U) {
        --mapped;
        int removed = vmm_unmap_page(va + mapped * PAGE_SIZE);
        KASSERT(removed == 0);
    }
    for (uint32_t i = 0U; i < 2U; ++i) {
        if (source[i] != 0U) pmm_free_frame(source[i]);
    }
    KASSERT(address_space_count == 0U);
    KASSERT(pmm_free_frame_count() == initial);
    KASSERT(x86_paging_read_root() == vmm_kernel_root());
    irq_guard_leave(irq);
    return status;
}

/*
 * Exercise real CPU translations, not only the page-table walker.
 * Deliberately reuse virtual addresses under different physical mappings
 * and CR3 roots. All reads/writes below are volatile memory accesses in
 * the active address space. No process is allowed to run during this test.
 */
int vmm_test_tlb(void)
{
    const uintptr_t irq = irq_guard_enter();
    const uintptr_t global_va = 0x05000000U;
    const uintptr_t private_va = 0x05400000U;
    if (!vmm_enabled || !temp_window_ready || address_space_count != 0U ||
        x86_paging_read_root() != vmm_kernel_root() ||
        x86_paging_table(page_directory, x86_paging_directory_index(global_va)) != 0 ||
        x86_paging_table(page_directory, x86_paging_directory_index(private_va)) != 0) {
        irq_guard_leave(irq);
        return -1;
    }

    const uint32_t initial = pmm_free_frame_count();
    const uint32_t pattern[4] = {0xC0011001U, 0xC0011002U, 0xC0012001U, 0xC0012002U};
    uint32_t frames[4] = {0U, 0U, 0U, 0U};
    vmm_space_t a = VMM_SPACE_NONE, b = VMM_SPACE_NONE;
    uint32_t mapped = 0U;
    int status = -1;
    volatile uint32_t *first = (volatile uint32_t *)global_va;
    volatile uint32_t *second = (volatile uint32_t *)(global_va + PAGE_SIZE);
    volatile uint32_t *private = (volatile uint32_t *)private_va;

    for (uint32_t i = 0U; i < 4U; ++i) {
        frames[i] = pmm_alloc_frame_above(ARCH_MM_BOOTSTRAP_IDENTITY_END);
        if (frames[i] == 0U) goto cleanup;
        if (vmm_copy_to_phys(frames[i], &pattern[i], sizeof(pattern[i])) != 0) goto cleanup;
    }
    a = vmm_create_address_space();
    if (a == VMM_SPACE_NONE) goto cleanup;
    b = vmm_create_address_space();
    if (b == VMM_SPACE_NONE) goto cleanup;

    if (vmm_map_pages(global_va, frames, 2U, VMM_PAGE_RW) != 0) goto cleanup;
    mapped = 2U;
    KASSERT(*first == pattern[0] && *second == pattern[1]);

    /* Populate translations in both private roots before replacing a batch. */
    vmm_switch_address_space(a);
    KASSERT(vmm_current_space() == a);
    KASSERT(*first == pattern[0] && *second == pattern[1]);
    vmm_switch_address_space(b);
    KASSERT(vmm_current_space() == b);
    KASSERT(*first == pattern[0] && *second == pattern[1]);

    uint32_t reversed[2] = {frames[1], frames[0]};
    if (vmm_map_pages(global_va, reversed, 2U, VMM_PAGE_RW) != 0) goto cleanup;
    /* No CR3 reload here: INVLPG must make both new translations visible. */
    KASSERT(vmm_current_space() == b);
    KASSERT(*first == pattern[1] && *second == pattern[0]);
    vmm_switch_address_space(a);
    KASSERT(*first == pattern[1] && *second == pattern[0]);
    vmm_switch_address_space(vmm_kernel_space());
    KASSERT(*first == pattern[1] && *second == pattern[0]);

    /* Remove the last PTE of the table, then recreate it at the same VA. */
    vmm_switch_address_space(a);
    for (uint32_t i = 0U; i < 2U; ++i) {
        int result = vmm_unmap_page(global_va + (uintptr_t)i * PAGE_SIZE);
        KASSERT(result == 0);
        --mapped;
    }
    KASSERT(x86_paging_table(x86_paging_directory(x86_root_from_space(a)),
        x86_paging_directory_index(global_va)) == 0);
    if (vmm_map_pages(global_va, frames, 2U, VMM_PAGE_RW) != 0) goto cleanup;
    mapped = 2U;
    KASSERT(*first == pattern[0] && *second == pattern[1]);
    vmm_switch_address_space(b);
    KASSERT(*first == pattern[0] && *second == pattern[1]);
    vmm_switch_address_space(vmm_kernel_space());

    /* Same virtual address, distinct private physical pages. */
    if (vmm_map_user_page(a, private_va, frames[2], VMM_PAGE_RW) != 0) goto cleanup;
    frames[2] = 0U; /* Ownership transferred. */
    if (vmm_map_user_page(b, private_va, frames[3], VMM_PAGE_RW) != 0) goto cleanup;
    frames[3] = 0U;
    vmm_switch_address_space(a);
    KASSERT(vmm_current_space() == a && *private == pattern[2]);
    *private = 0xC0012AAAU;
    vmm_switch_address_space(b);
    KASSERT(vmm_current_space() == b && *private == pattern[3]);
    *private = 0xC0012BBBU;
    vmm_switch_address_space(a);
    KASSERT(*private == 0xC0012AAAU);
    vmm_switch_address_space(b);
    KASSERT(*private == 0xC0012BBBU);
    vmm_switch_address_space(vmm_kernel_space());
    KASSERT(vmm_translate(private_va) == 0U);
    KASSERT(vmm_wp_is_enabled());
    status = 0;

cleanup:
    vmm_switch_address_space(vmm_kernel_space());
    while (mapped != 0U) {
        --mapped;
        int removed = vmm_unmap_page(global_va + (uintptr_t)mapped * PAGE_SIZE);
        KASSERT(removed == 0);
    }
    if (b != VMM_SPACE_NONE) vmm_destroy_address_space(b);
    if (a != VMM_SPACE_NONE) vmm_destroy_address_space(a);
    for (uint32_t i = 0U; i < 4U; ++i) {
        if (frames[i] != 0U) pmm_free_frame(frames[i]);
    }
    KASSERT(x86_paging_read_root() == vmm_kernel_root());
    KASSERT(address_space_count == 0U);
    KASSERT(pmm_free_frame_count() == initial);
    irq_guard_leave(irq);
    return status;
}

/* Independent of scheduler state; exercise allocated and inherited global
 * mappings, actual accesses after CR3 switches, pinned tables and OOM. */
int vmm_test_kernel_stacks(void)
{
    const uintptr_t irq = irq_guard_enter();
    if (!vmm_enabled || !temp_window_ready || address_space_count != 0U ||
        vmm_current_space() != vmm_kernel_space()) {
        irq_guard_leave(irq);
        return -1;
    }
    for (uint32_t i = 0U; i < KSTACK_SLOTS; ++i) {
        if (kernel_stack_frames[i] != 0U) {
            irq_guard_leave(irq);
            return -1;
        }
    }

    const uint32_t initial = pmm_free_frame_count();
    void *stacks[KSTACK_SLOTS] = {0};
    vmm_space_t a = VMM_SPACE_NONE, b = VMM_SPACE_NONE;
    uint32_t held = 0U;
    int status = -1;

    /* Allocate before AND after creating private spaces. */
    stacks[0] = vmm_alloc_kernel_stack();
    if (stacks[0] == 0) goto cleanup;
    a = vmm_create_address_space();
    b = vmm_create_address_space();
    if (a == VMM_SPACE_NONE || b == VMM_SPACE_NONE) goto cleanup;
    stacks[1] = vmm_alloc_kernel_stack();
    if (stacks[1] == 0) goto cleanup;

    uintptr_t first = (uintptr_t)stacks[0];
    uintptr_t second = (uintptr_t)stacks[1];
    uint32_t frame = kernel_stack_frames[0];
    KASSERT(first == kstack_base(0U) && second == kstack_base(1U));
    KASSERT(frame != kernel_stack_frames[1]);
    kstack_verify_all(first, frame);
    kstack_verify_all(second, kernel_stack_frames[1]);
    KASSERT(vmm_is_kernel_stack_guard(first - 1U));
    KASSERT(!vmm_is_kernel_stack_guard(first));
    /* Generic maps/unmaps may not alter stack or guard PTEs. */
    KASSERT(vmm_map_page(first - PAGE_SIZE, frame, VMM_PAGE_RW) != 0);
    KASSERT(vmm_map_page(first, frame, VMM_PAGE_RW) != 0);
    KASSERT(vmm_unmap_page(first) != 0);
    KASSERT(vmm_free_kernel_stack((void *)(first - PAGE_SIZE)) != 0);

    volatile uint32_t *probe = (volatile uint32_t *)first;
    KASSERT(*probe == 0U);
    *probe = 0xC0DEC0DEU;
    vmm_switch_address_space(a);
    KASSERT(*probe == 0xC0DEC0DEU);
    *probe = 0x12345678U;
    vmm_switch_address_space(b);
    KASSERT(*probe == 0x12345678U);

    KASSERT(vmm_free_kernel_stack(stacks[0]) == 0);
    stacks[0] = 0;
    KASSERT(!vmm_is_kernel_stack_guard(first - 1U));
    KASSERT(vmm_free_kernel_stack((void *)first) != 0);
    stacks[0] = vmm_alloc_kernel_stack();
    if (stacks[0] == 0) goto cleanup;
    KASSERT((uintptr_t)stacks[0] == first && *probe == 0U);

    /* Reap/destroy an address space without freeing the borrowed stacks. */
    vmm_switch_address_space(vmm_kernel_space());
    vmm_destroy_address_space(a);
    a = VMM_SPACE_NONE;
    vmm_destroy_address_space(b);
    b = VMM_SPACE_NONE;
    kstack_verify_all(first, kernel_stack_frames[0]);

    /* Saturate the slots and prove release/reuse after capacity failure. */
    for (uint32_t i = 2U; i < KSTACK_SLOTS; ++i) {
        stacks[i] = vmm_alloc_kernel_stack();
        if (stacks[i] == 0) goto cleanup;
        KASSERT((uintptr_t)stacks[i] == kstack_base(i));
    }
    uint32_t saturated = pmm_free_frame_count();
    KASSERT(vmm_alloc_kernel_stack() == 0);
    KASSERT(pmm_free_frame_count() == saturated);

    for (uint32_t i = 0U; i < KSTACK_SLOTS; ++i) {
        KASSERT(vmm_free_kernel_stack(stacks[i]) == 0);
        stacks[i] = 0;
    }
    KASSERT(pmm_free_frame_count() == initial);

    /* Real physical exhaustion with vacant slots, then retry. */
    held = mm_test_hold_free_frames();
    KASSERT(pmm_free_frame_count() == 0U);
    KASSERT(vmm_alloc_kernel_stack() == 0);
    KASSERT(pmm_free_frame_count() == 0U);
    mm_test_release_held_frames(held);
    held = 0U;
    KASSERT(pmm_free_frame_count() == initial);
    stacks[0] = vmm_alloc_kernel_stack();
    if (stacks[0] == 0) goto cleanup;
    KASSERT((uintptr_t)stacks[0] == first);
    status = 0;

cleanup:
    vmm_switch_address_space(vmm_kernel_space());
    if (a != VMM_SPACE_NONE) vmm_destroy_address_space(a);
    if (b != VMM_SPACE_NONE) vmm_destroy_address_space(b);
    for (uint32_t i = 0U; i < KSTACK_SLOTS; ++i) {
        if (stacks[i] != 0) KASSERT(vmm_free_kernel_stack(stacks[i]) == 0);
    }
    if (held != 0U) mm_test_release_held_frames(held);
    KASSERT(pmm_free_frame_count() == initial && address_space_count == 0U);
    KASSERT(x86_paging_table(page_directory, VMM_TEMP_DIR_INDEX) != 0);
    irq_guard_leave(irq);
    return status;
}
