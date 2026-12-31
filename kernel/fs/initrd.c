// SPDX-License-Identifier: Apache-2.0
#include <kernel/initrd.h>

#define TAR_BLOCK_SIZE 512U

struct tar_header {
    char name[100];     // Nome ou caminho do arquivo
    char mode[8];       // Permissões em Octal
    char uid[8];        // User ID em Octal
    char gid[8];        // Group ID em Octal
    char size[12];      // Tamanho do arquivo em bytes (Octal)
    char mtime[12];     // Data de modificação (Octal)
    char checksum[8];   // Checksum do cabeçalho
    char typeflag;      // Tipo de entrada ('0': Arquivo normal, '5': Diretório)
    char linkname[100]; // Nome do link simbólico/hardlink
    char magic[6];      // Assinatura "ustar"
    char version[2];    // Versão do formato ustar
    char uname[32];     // Nome do usuário
    char gname[32];     // Nome do grupo
    char devmajor[8];   // Dispositivo Major
    char devminor[8];   // Dispositivo Minor
    char prefix[155];   // Prefixo do caminho longo
    char pad[12];       // Padding para alinhar a 512 bytes
};

_Static_assert(sizeof(struct tar_header) == TAR_BLOCK_SIZE, "USTAR header layout");
_Static_assert(sizeof(INITRD_MANIFEST) - 1U <= 128U, "manifest too large");

static int equal(const void *left, const void *right, uint32_t size)
{
    const uint8_t *a = left, *b = right;
    for (uint32_t i = 0; i < size; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}

static int zeros(const void *bytes, uint32_t size)
{
    const uint8_t *p = bytes;
    for (uint32_t i = 0; i < size; ++i)
        if (p[i] != 0) return 0;
    return 1;
}

static int octal(const char *p, uint32_t n, uint32_t *value)
{
    uint32_t i = 0, v = 0;
    while (i < n && p[i] == ' ') ++i;
    const uint32_t start = i;
    while (i < n && p[i] >= '0' && p[i] <= '7') {
        if (v > (UINT32_MAX >> 3)) return -1;
        v = (v << 3) | (uint32_t)(p[i++] - '0');
    }
    if (i == start) return -1;
    for (; i < n; ++i)
        if (p[i] != '\0' && p[i] != ' ') return -1;
    *value = v;
    return 0;
}

static int header_ok(const struct tar_header *h)
{
    const uint8_t *raw = (const uint8_t *)h;
    uint32_t sum = 0, stored;
    if (!equal(h->magic, "ustar", 6) || !equal(h->version, "00", 2) ||
        !zeros(h->prefix, sizeof(h->prefix)) ||
        octal(h->checksum, sizeof(h->checksum), &stored) != 0)
        return 0;
    /* The eight checksum bytes at offset 148 count as ASCII spaces. */
    for (uint32_t i = 0; i < TAR_BLOCK_SIZE; ++i)
        sum += (i >= 148 && i < 156) ? 32U : raw[i];
    return sum == stored;
}

/* Restrict names to one canonical spelling, including the metadata path. */
static int canonical(char *path, int directory)
{
    uint32_t start = 0;
    for (uint32_t i = 0; ; ++i) {
        if (path[i] != '/' && path[i] != '\0') continue;
        if (i == start || (i - start == 1 && path[start] == '.') ||
            (i - start == 2 && path[start] == '.' && path[start + 1] == '.'))
            return 0;
        if (path[i] == '\0') return 1;
        if (directory && path[i + 1] == '\0') {
            path[i] = '\0';
            return 1;
        }
        start = i + 1;
    }
}

/* Only printable, non-empty tokens on LF-terminated lines. */
static int token_ok(const uint8_t *p, uint32_t n)
{
    if (!n) return 0;
    for (uint32_t i = 0; i < n; ++i)
        if (p[i] < 33U || p[i] > 126U || p[i] == '=') return 0;
    return 1;
}

static const char *check_manifest(const uint8_t *data, uint32_t size)
{
    static const char prefix[] = INITRD_MAGIC "arch=";
    static const char separator[] = "\nversion=";
    const char *invalid = "initrd: invalid manifest";
    if (size > 128U || size < sizeof(prefix) ||
        !equal(data, prefix, sizeof(prefix) - 1U) || data[size - 1U] != '\n')
        return invalid;

    const uint8_t *arch = data + sizeof(prefix) - 1U;
    size -= sizeof(prefix) - 1U;
    uint32_t n = 0;
    while (n < size && arch[n] != '\n') ++n;
    if (!token_ok(arch, n) || size - n < sizeof(separator) ||
        !equal(arch + n, separator, sizeof(separator) - 1U))
        return invalid;
    const uint8_t *version = arch + n + sizeof(separator) - 1U;
    uint32_t len = size - n - sizeof(separator); /* Exclude trailing LF. */
    if (!token_ok(version, len)) return invalid;
    if (n != sizeof(CZK_ARCH) - 1U || !equal(arch, CZK_ARCH, n))
        return "initrd: architecture mismatch; expected " CZK_ARCH;
    if (len != sizeof(CZK_INITRD_VERSION) - 1U || !equal(version, CZK_INITRD_VERSION, len))
        return "initrd: version mismatch; expected " CZK_INITRD_VERSION;
    return 0;
}

static const char *walk(const uint8_t *p, uint32_t remaining, initrd_entry_fn add)
{
    int found = 0;
    while (remaining >= TAR_BLOCK_SIZE) {
        if (zeros(p, TAR_BLOCK_SIZE)) {
            if (remaining < 2U * TAR_BLOCK_SIZE || !zeros(p, remaining))
                return "initrd: invalid archive trailer";
            return found ? 0 : "initrd: missing manifest";
        }
        const struct tar_header *h = (const struct tar_header *)p;
        uint32_t size;
        if (!header_ok(h) || octal(h->size, sizeof(h->size), &size) != 0)
            return "initrd: invalid USTAR header";

        p += TAR_BLOCK_SIZE;
        remaining -= TAR_BLOCK_SIZE;
        /* remaining is block aligned, so rounding size up now cannot wrap. */
        if (size > remaining) return "initrd: truncated entry";
        uint32_t padded = (size + TAR_BLOCK_SIZE - 1U) & ~(TAR_BLOCK_SIZE - 1U);
        int directory = h->typeflag == '5';
        if (directory ? size != 0 : (h->typeflag != '0' && h->typeflag != 0))
            return "initrd: unsupported entry";

        char path[sizeof(h->name) + 1U];
        uint32_t n = 0;
        while (n < sizeof(h->name) && h->name[n]) {
            path[n] = h->name[n];
            ++n;
        }
        path[n] = 0;
        if (!zeros(h->name + n, sizeof(h->name) - n) || !canonical(path, directory))
            return "initrd: invalid path";

        const uint32_t key_len = sizeof(INITRD_MANIFEST_PATH) - 1U;
        if (n >= key_len &&
            equal(path, INITRD_MANIFEST_PATH, key_len) &&
            (path[key_len] == 0 ||
             path[key_len] == '/')) {
            if (found) return "initrd: duplicate manifest";
            if (directory || n != key_len)
                return "initrd: invalid manifest";
            const char *error = check_manifest(p, size);
            if (error) return error;
            found = 1;
        } else if (add && add(path, directory, (uintptr_t)p, size) != 0) {
            return "initrd: RAMFS import failed";
        }
        p += padded;
        remaining -= padded;
    }
    return "initrd: missing archive trailer";
}

const char *initrd_load(const uint8_t *image, uint32_t length, initrd_entry_fn add)
{
    if (!image || !length || length % TAR_BLOCK_SIZE != 0)
        return "initrd: invalid archive length";
    const char *error = walk(image, length, 0);
    if (error || !add) return error;
    return walk(image, length, add);
}
