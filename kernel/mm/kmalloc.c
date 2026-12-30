#include <kernel/kmalloc.h>
#include <kernel/pmm.h>
#include <kernel/vmm.h>
#include <kernel/klog.h>
#include <kernel/assert.h>
#include <kernel/irq_guard.h>

/* Constantes de alinhamento, tamanho de página e limites do Heap do Kernel */
#define KMALLOC_ALIGN        16U
#define KMALLOC_PAGE_SIZE    VMM_PAGE_SIZE
#define KMALLOC_HEAP_START   ARCH_MM_KERNEL_HEAP_START
#define KMALLOC_HEAP_END     ARCH_MM_KERNEL_HEAP_END
#define KMALLOC_MIN_SPLIT    32U
#define KMALLOC_HEAP_PAGES   ((KMALLOC_HEAP_END - KMALLOC_HEAP_START) / KMALLOC_PAGE_SIZE)

/* Marcadores de integridade e poison bytes para detecção de corrupção/uso de memória livre */
#define KMALLOC_MAGIC        0x4B484541U
#define KMALLOC_POISON_ALLOC 0xCDU
#define KMALLOC_POISON_FREE  0xDDU

/**
 * Cabeçalho de metadados para cada bloco de memória alocado/livre no Heap.
 */
typedef struct kmalloc_block {
    uint32_t magic;             // Marcador Mágico de validação (KMALLOC_MAGIC)
    uint32_t size;              // Tamanho do payload do bloco (excluindo o cabeçalho)
    uint8_t free;               // Flag de estado: 1 para livre, 0 para ocupado
    uint8_t _pad[3];            // Padding explícito para manter alinhamento de 32 bits
    struct kmalloc_block *next; // Próximo bloco na lista duplamente encadeada
    struct kmalloc_block *prev; // Bloco anterior na lista duplamente encadeada
} kmalloc_block_t;

/* Limite atual de páginas mapeadas e ponteiro inicial do heap */
static uintptr_t heap_limit;
static kmalloc_block_t *heap_head;
static uint8_t kheap_check_locked(void);

/* One frame address per possible heap page. Bounded BSS, not task stack.
 * Access is serialized by the outer allocator IRQ guard in this UP kernel. */
static uint32_t heap_pending_frames[KMALLOC_HEAP_PAGES];

/* Arredonda um valor para cima para o múltiplo de alinhamento especificado */
static uint32_t align_up(uint32_t value, uint32_t align) {
    return (value + align - 1U) & ~(align - 1U);
}

/* Avança um ponteiro por um deslocamento em bytes */
static uint8_t *ptr_add(void *ptr, uint32_t off) {
    return (uint8_t *)((uintptr_t)ptr + (uintptr_t)off);
}

/* Retorna o tamanho em bytes do cabeçalho de metadados de um bloco */
static uint32_t block_overhead(void) {
    return align_up((uint32_t)sizeof(kmalloc_block_t), KMALLOC_ALIGN);
}

/* Copia memória byte a byte entre áreas do kernel */
static void mem_copy(uint8_t *dst, const uint8_t *src, uint32_t size) {
    for (uint32_t i = 0; i < size; ++i) dst[i] = src[i];
}

/* Preenche uma região de memória com um determinado byte (poisoning/zeroing) */
static void mem_fill(uint8_t *dst, uint8_t value, uint32_t size) {
    for (uint32_t i = 0; i < size; ++i) dst[i] = value;
}

/* Zera uma região de memória */
static void mem_zero(uint8_t *dst, uint32_t size) {
    mem_fill(dst, 0U, size);
}

/* Inicializa os campos do cabeçalho de um novo bloco de memória */
static void block_init(kmalloc_block_t *blk, uint32_t size, uint8_t free) {
    blk->magic = KMALLOC_MAGIC;
    blk->size = size;
    blk->free = free;
    blk->_pad[0] = blk->_pad[1] = blk->_pad[2] = 0;
    blk->next = 0;
    blk->prev = 0;
}

_Static_assert(KMALLOC_ALIGN != 0U && (KMALLOC_ALIGN & (KMALLOC_ALIGN - 1U)) == 0U,
	"KMALLOC_ALIGN must be a power of two"
);

_Static_assert(KMALLOC_PAGE_SIZE % KMALLOC_ALIGN == 0U,
	"Page size must preserve heap alignment"
);

_Static_assert(KMALLOC_HEAP_START % KMALLOC_ALIGN == 0U,
	"Heap base must be aligned"
);

_Static_assert(KMALLOC_HEAP_END % KMALLOC_PAGE_SIZE == 0U,
	"Heap end must be page aligned"
);

_Static_assert(KMALLOC_PAGE_SIZE == VMM_PAGE_SIZE &&
               KMALLOC_PAGE_SIZE == PMM_FRAME_SIZE,
               "PMM, VMM and heap page sizes must match");
_Static_assert(KMALLOC_HEAP_START % KMALLOC_PAGE_SIZE == 0U &&
               KMALLOC_HEAP_END > KMALLOC_HEAP_START,
               "Heap bounds must describe a nonempty page-aligned range");
_Static_assert(KMALLOC_HEAP_START / VMM_MAP_BATCH_SPAN ==
               (KMALLOC_HEAP_END - 1U) / VMM_MAP_BATCH_SPAN,
               "Current heap must fit within one VMM batch span");

/* Verifica se um ponteiro aponta para um bloco válido no intervalo do heap e sem corrupção de magic */
static uint8_t block_is_valid(
    const kmalloc_block_t *blk
)
{
    if (!blk) {
        return 0U;
    }

    const uintptr_t addr = (uintptr_t)blk;
    const uint32_t overhead = block_overhead();

    if (heap_limit < KMALLOC_HEAP_START ||
        heap_limit > KMALLOC_HEAP_END) {

        return 0U;
    }

    if (addr < KMALLOC_HEAP_START ||
        addr >= heap_limit) {

        return 0U;
    }

    if ((addr & (KMALLOC_ALIGN - 1U)) != 0U) {
        return 0U;
    }

    const uintptr_t remaining =
        heap_limit - addr;

    if (remaining < overhead) {
        return 0U;
    }

    if (blk->magic != KMALLOC_MAGIC) {
        return 0U;
    }

    if (blk->free != 0U && blk->free != 1U) {
        return 0U;
    }

    if (blk->size == 0U) {
        return 0U;
    }

    if ((blk->size & (KMALLOC_ALIGN - 1U)) != 0U) {
        return 0U;
    }

    if (blk->size > remaining - overhead) {
        return 0U;
    }

    return 1U;
}

/* Retorna o endereço do payload útil logo após o cabeçalho do bloco */
static void *block_payload(kmalloc_block_t *blk) {
    return (void *)ptr_add(blk, block_overhead());
}

/* Calcula o ponteiro do cabeçalho do bloco a partir de um ponteiro de payload */
static kmalloc_block_t *payload_to_block(void *ptr)
{
    if (!ptr) {
        return 0;
    }

    uintptr_t addr = (uintptr_t)ptr;

    if ((addr & (KMALLOC_ALIGN - 1U)) != 0U) {
        return 0;
    }

    if (addr < KMALLOC_HEAP_START + block_overhead() ||
        addr >= heap_limit) {

        return 0;
    }

    /*
     * Verify actual membership in the heap list.
     * A forged or stale header is not sufficient.
     */
    for (kmalloc_block_t *cur = heap_head;
         cur;
         cur = cur->next) {

        if (!block_is_valid(cur)) {
            return 0;
        }

        if (block_payload(cur) == ptr) {
            return cur;
        }
    }

    return 0;
}
/* Varre a lista até encontrar o último bloco do heap */
static kmalloc_block_t *find_last_block(void) {
    kmalloc_block_t *cur = heap_head;
    if (!cur) return 0;

    while (cur->next) {
        if (!block_is_valid(cur)) return 0;
        cur = cur->next;
    }

    return block_is_valid(cur) ? cur : 0;
}

/* Busca o primeiro bloco livre com tamanho suficiente (First-Fit) */
static kmalloc_block_t *find_first_fit(uint32_t size) {
    kmalloc_block_t *cur = heap_head;

    while (cur) {
        if (!block_is_valid(cur)) return 0;
        if (cur->free && cur->size >= size) return cur;
        cur = cur->next;
    }

    return 0;
}

/* Divide um bloco em dois caso o sobra do tamanho exceda o overhead e a sobra mínima */
static void split_block(kmalloc_block_t *blk, uint32_t wanted_size) {
    if (!blk || !block_is_valid(blk) || blk->size < wanted_size) return;

    uint32_t remain = blk->size - wanted_size;
    if (remain <= block_overhead() + KMALLOC_MIN_SPLIT) return;

    uintptr_t new_addr = (uintptr_t)block_payload(blk) + wanted_size;
    kmalloc_block_t *new_blk = (kmalloc_block_t *)new_addr;

    block_init(new_blk, remain - block_overhead(), 1);

    new_blk->next = blk->next;
    new_blk->prev = blk;

    if (blk->next) blk->next->prev = new_blk;

    blk->next = new_blk;
    blk->size = wanted_size;

    mem_fill((uint8_t *)block_payload(new_blk), KMALLOC_POISON_FREE, new_blk->size);
}

static uint8_t normalize_size(
    uint32_t size,
    uint32_t *aligned
)
{
    const uint32_t capacity =
        KMALLOC_HEAP_END - KMALLOC_HEAP_START;

    const uint32_t max_payload =
        capacity - block_overhead();

    if (!aligned || size == 0U) {
        return 0U;
    }

    if (size > max_payload) {
        return 0U;
    }

    if (size > UINT32_MAX - (KMALLOC_ALIGN - 1U)) {
        return 0U;
    }

    *aligned = align_up(size, KMALLOC_ALIGN);

    if (*aligned > max_payload) {
        return 0U;
    }

    return 1U;
}

/* Funde um bloco com o seu sucessor caso este também esteja livre */
static void coalesce_forward(kmalloc_block_t *blk)
{
    if (!block_is_valid(blk)) {
        return;
    }

    while (blk->next) {

        kmalloc_block_t *next = blk->next;

        if (!block_is_valid(next)) {
            return;
        }

        if (!next->free) {
            return;
        }

        uintptr_t expected =
            (uintptr_t)block_payload(blk) + blk->size;

        if ((uintptr_t)next != expected ||
            next->prev != blk) {

            return;
        }

        blk->size += block_overhead() + next->size;
        blk->next = next->next;

        if (blk->next) {
            blk->next->prev = blk;
        }

        /* Invalidate the absorbed block metadata. */
        next->magic = 0U;

        if (blk->free) {
            mem_fill(
                block_payload(blk),
                KMALLOC_POISON_FREE,
                blk->size
            );
        }
    }
}
/* Tenta realizar a fusão de blocos livres antes e depois do bloco especificado */
static kmalloc_block_t *coalesce_around(kmalloc_block_t *blk) {
    if (!blk || !block_is_valid(blk)) return 0;

    coalesce_forward(blk);

    if (blk->prev && blk->prev->free) {
        blk = blk->prev;
        coalesce_forward(blk);
    }

    return blk;
}

/*
 * Grow the backing store transactionally. No old mapping or heap metadata
 * changes until all data frames and page tables have been prepared.
 * The caller holds the IRQ guard until the linked-list update is complete.
 */
static int map_heap_pages(uint32_t bytes_needed)
{
    KASSERT(heap_limit >= KMALLOC_HEAP_START);
    KASSERT(heap_limit <= KMALLOC_HEAP_END);
    KASSERT((heap_limit & (KMALLOC_PAGE_SIZE - 1U)) == 0U);

    const uintptr_t old_limit = heap_limit;
    if (bytes_needed == 0U ||
        (bytes_needed & (KMALLOC_PAGE_SIZE - 1U)) != 0U ||
        bytes_needed > KMALLOC_HEAP_END - old_limit) {
        return -1;
    }

    const uint32_t pages = bytes_needed / KMALLOC_PAGE_SIZE;
    KASSERT(pages <= KMALLOC_HEAP_PAGES);
    const uint32_t before = pmm_free_frame_count();
    uint32_t acquired = 0U;

    /* Phase 1: acquire everything; failure leaves all old PTEs intact. */
    while (acquired < pages) {
        uint32_t frame = pmm_alloc_frame();
        if (frame == 0U) {
            goto rollback;
        }
        KASSERT((frame & (KMALLOC_PAGE_SIZE - 1U)) == 0U);
        KASSERT(!pmm_is_table_frame(frame));
        KASSERT(heap_pending_frames[acquired] == 0U);
        heap_pending_frames[acquired++] = frame;
    }

    /* Phase 2: the VMM either publishes the entire range or none of it. */
    if (vmm_map_pages(old_limit, heap_pending_frames, pages, VMM_PAGE_RW) != 0) {
        goto rollback;
    }

    mem_zero((uint8_t *)old_limit, bytes_needed);
    heap_limit = old_limit + bytes_needed;
    for (uint32_t i = 0U; i < acquired; ++i) {
        heap_pending_frames[i] = 0U;
    }
    return 0;

rollback:
    while (acquired != 0U) {
        --acquired;
        pmm_free_frame(heap_pending_frames[acquired]);
        heap_pending_frames[acquired] = 0U;
    }
    KASSERT(heap_limit == old_limit);
    KASSERT(pmm_free_frame_count() == before);
    KASSERT(kheap_check_locked());
    return -1;
}

/* Expande o limite do heap mapeando novas páginas para acomodar uma nova alocação */
static kmalloc_block_t *grow_heap(uint32_t wanted_size) {
    kmalloc_block_t *last = find_last_block();

    /* Se o último bloco do heap estiver livre, expande ele em vez de criar um novo */
    if (last && last->free) {
        if (last->size < wanted_size) {
            uint32_t missing = wanted_size - last->size;
            uint32_t bytes = align_up(missing, KMALLOC_PAGE_SIZE);
            uint32_t old_size = last->size;

            if (map_heap_pages(bytes) != 0) return 0;

            last->size += bytes;
            mem_fill((uint8_t *)block_payload(last) + old_size, KMALLOC_POISON_FREE, bytes);
            KASSERT(kheap_check_locked());
        }
        return last;
    }

    uintptr_t region_start = heap_limit;

    if (map_heap_pages(align_up(block_overhead() + wanted_size, KMALLOC_PAGE_SIZE)) != 0)
        return 0;

    kmalloc_block_t *new_blk = (kmalloc_block_t *)region_start;

    block_init(new_blk, (heap_limit - region_start) - block_overhead(), 1);
    mem_fill((uint8_t *)block_payload(new_blk), KMALLOC_POISON_FREE, new_blk->size);

    if (!heap_head) {
        heap_head = new_blk;
    } else {
        last->next = new_blk;
        new_blk->prev = last;
    }

    KASSERT(kheap_check_locked());
    return new_blk;
}

/* Inicializa o subsistema de alocação de memória virtual do Kernel */
void kmalloc_init(void) {
    heap_limit = KMALLOC_HEAP_START;
    heap_head = 0;
}

/**
 * Aloca um bloco contíguo de memória de no mínimo 'size' bytes.
 * Garante alinhamento a 16 bytes e preenche a área com o padrão KMALLOC_POISON_ALLOC (0xCD).
 */
static void *kmalloc_locked(uint32_t size)
{
    uint32_t aligned;

    if (!normalize_size(size, &aligned)) {
        return 0;
    }

    if (!kheap_check_locked()) {
        klog_warn("kmalloc: heap corruption detected");
        return 0;
    }

    kmalloc_block_t *blk =
        find_first_fit(aligned);

    if (!blk) {

        blk = grow_heap(aligned);

        if (!blk) {
            return 0;
        }
    }

    split_block(blk, aligned);

    blk->free = 0U;

    mem_fill(
        block_payload(blk),
        KMALLOC_POISON_ALLOC,
        blk->size
    );

    return block_payload(blk);
}
/**
 * Libera um bloco de memória alocado anteriormente por kmalloc.
 * Preenche a área liberada com KMALLOC_POISON_FREE (0xDD) e realiza fusão com vizinhos livres.
 */
static void kfree_locked(void *ptr)
{
    if (!ptr) {
        return;
    }

    if (!kheap_check_locked()) {
        klog_warn("kfree: heap corruption detected");
        return;
    }

    kmalloc_block_t *blk = payload_to_block(ptr);

    if (!blk) {
        klog_warn("kfree: invalid pointer");
        return;
    }

    if (blk->free) {
        klog_warn("kfree: double free detected");
        return;
    }

    blk->free = 1U;

    mem_fill(
        block_payload(blk),
        KMALLOC_POISON_FREE,
        blk->size
    );

    coalesce_around(blk);
}
/**
 * Redimensiona uma alocação de memória existente para um novo tamanho.
 * Tenta reaproveitar o bloco atual ou realizar fusão com o bloco seguinte antes de realocar.
 */
static void *krealloc_locked(void *ptr, uint32_t size)
{
    uint32_t aligned;

    if (!ptr) {
        return kmalloc_locked(size);
    }

    if (size == 0U) {
        kfree_locked(ptr);
        return 0;
    }

    if (!normalize_size(size, &aligned)) {
        return 0;
    }

    if (!kheap_check_locked()) {
        klog_warn("krealloc: heap corruption detected");
        return 0;
    }

    kmalloc_block_t *blk = payload_to_block(ptr);

    if (!blk || blk->free) {
        return 0;
    }

    const uint32_t old_size = blk->size;

    /*
     * Case 1: shrink or reuse the current block.
     */
    if (old_size >= aligned) {

        split_block(blk, aligned);

        if (blk->next && blk->next->free) {
            coalesce_forward(blk->next);
        }

        return ptr;
    }

    /*
     * Case 2: expand into the adjacent free block.
     */
    if (blk->next && blk->next->free) {

        const uint32_t combined =
            blk->size +
            block_overhead() +
            blk->next->size;

        if (combined >= aligned) {

            coalesce_forward(blk);
            split_block(blk, aligned);

            mem_fill(
                ptr_add(ptr, old_size),
                KMALLOC_POISON_ALLOC,
                blk->size - old_size
            );

            return ptr;
        }
    }

    /*
     * Case 3: allocate a new block.
     *
     * If allocation fails, the original allocation
     * must remain valid and unchanged.
     */
    void *new_ptr = kmalloc_locked(aligned);

    if (!new_ptr) {
        return 0;
    }

    mem_copy(
        new_ptr,
        ptr,
        old_size
    );

    kfree_locked(ptr);

    return new_ptr;
}
/* Serialize the complete operation, not only the backing-page update:
 * publishing the heap limit and list metadata is one indivisible action
 * for the current uniprocessor scheduler. */
void *kmalloc(uint32_t size)
{
    uintptr_t state = irq_guard_enter();
    void *ptr = kmalloc_locked(size);
    irq_guard_leave(state);
    return ptr;
}

void kfree(void *ptr)
{
    uintptr_t state = irq_guard_enter();
    kfree_locked(ptr);
    irq_guard_leave(state);
}

void *krealloc(void *ptr, uint32_t size)
{
    uintptr_t state = irq_guard_enter();
    void *result = krealloc_locked(ptr, size);
    irq_guard_leave(state);
    return result;
}

/* Retorna o total de bytes ocupados por blocos ativos (excluindo overhead) */
static uint32_t kmalloc_bytes_used_locked(void) {
    uint32_t total = 0;
    for (kmalloc_block_t *cur = heap_head; cur; cur = cur->next)
        if (!cur->free) total += cur->size;
    return total;
}

/* Retorna o total de bytes livres disponíveis nos blocos do heap */
static uint32_t kmalloc_bytes_free_locked(void) {
    uint32_t total = 0;
    for (kmalloc_block_t *cur = heap_head; cur; cur = cur->next)
        if (cur->free) total += cur->size;
    return total;
}

/* Retorna o tamanho total mapeado do Heap em memória virtual */
static uint32_t kmalloc_bytes_mapped_locked(void) {
    return heap_limit - KMALLOC_HEAP_START;
}

/* Retorna o número de blocos (livres e ocupados) na lista do heap */
static uint32_t kmalloc_block_count_locked(void) {
    uint32_t count = 0;
    for (kmalloc_block_t *cur = heap_head; cur; cur = cur->next)
        count++;
    return count;
}

/* Valida a consistência estrutural e integridade dos ponteiros de toda a cadeia do heap */
static uint8_t kheap_check_locked(void)
{
    if (heap_limit < KMALLOC_HEAP_START ||
        heap_limit > KMALLOC_HEAP_END) {

        return 0U;
    }

    if ((heap_limit & (KMALLOC_PAGE_SIZE - 1U)) != 0U) {
        return 0U;
    }

    if (!heap_head) {
        return (uint8_t)(
            heap_limit == KMALLOC_HEAP_START
        );
    }

    uintptr_t expected = KMALLOC_HEAP_START;
    kmalloc_block_t *prev = 0;
    kmalloc_block_t *cur = heap_head;

    while (cur) {

        /*
         * Every block must start exactly where
         * the preceding block ends.
         */
        if ((uintptr_t)cur != expected) {
            return 0U;
        }

        if (!block_is_valid(cur)) {
            return 0U;
        }

        if (cur->prev != prev) {
            return 0U;
        }

        /*
         * Adjacent free blocks should have
         * been coalesced.
         */
        if (prev && prev->free && cur->free) {
            return 0U;
        }

        expected += block_overhead();
        expected += cur->size;

        if (cur->next) {

            if (expected >= heap_limit) {
                return 0U;
            }

            if ((uintptr_t)cur->next != expected) {
                return 0U;
            }

        } else {

            if (expected != heap_limit) {
                return 0U;
            }
        }

        prev = cur;
        cur = cur->next;
    }

    return (uint8_t)(expected == heap_limit);
}

uint32_t kmalloc_bytes_used(void)
{
    uintptr_t state = irq_guard_enter();
    uint32_t result = kmalloc_bytes_used_locked();
    irq_guard_leave(state);
    return result;
}

uint32_t kmalloc_bytes_free(void)
{
    uintptr_t state = irq_guard_enter();
    uint32_t result = kmalloc_bytes_free_locked();
    irq_guard_leave(state);
    return result;
}

uint32_t kmalloc_block_count(void)
{
    uintptr_t state = irq_guard_enter();
    uint32_t result = kmalloc_block_count_locked();
    irq_guard_leave(state);
    return result;
}

uint32_t kmalloc_bytes_mapped(void)
{
    uintptr_t state = irq_guard_enter();
    uint32_t result = kmalloc_bytes_mapped_locked();
    irq_guard_leave(state);
    return result;
}

uint8_t kheap_check(void)
{
    uintptr_t state = irq_guard_enter();
    uint8_t result = kheap_check_locked();
    irq_guard_leave(state);
    return result;
}
