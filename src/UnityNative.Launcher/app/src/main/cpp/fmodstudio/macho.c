#include "macho.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define FAT_MAGIC 0xcafebabeu
#define FAT_MAGIC_64 0xcafebabfu
#define MH_MAGIC_64 0xfeedfacfu
#define MH_DYLIB 6u
#define MH_BUNDLE 8u
#define CPU_TYPE_ARM64 0x0100000c
#define CPU_SUBTYPE_MASK 0x00ffffff
#define CPU_SUBTYPE_ARM64E 2

#define LC_REQ_DYLD 0x80000000u
#define LC_SEGMENT_64 0x19u
#define LC_SYMTAB 0x2u
#define LC_DYLD_INFO 0x22u
#define LC_DYLD_INFO_ONLY (0x22u | LC_REQ_DYLD)
#define LC_DYLD_CHAINED_FIXUPS (0x34u | LC_REQ_DYLD)

#define SG_READ_ONLY 0x10u
#define SECTION_TYPE 0xffu
#define S_MOD_INIT_FUNC_POINTERS 0x9u
#define S_THREAD_LOCAL_REGULAR 0x11u
#define S_THREAD_LOCAL_INIT_FUNCTION_POINTERS 0x15u
#define S_INIT_FUNC_OFFSETS 0x16u

#define N_STAB 0xe0
#define N_PEXT 0x10
#define N_TYPE 0x0e
#define N_EXT 0x01
#define N_SECT 0x0e

#define BIND_SYMBOL_FLAGS_WEAK_IMPORT 0x1
#define MAX_SEGMENTS 16
#define MAX_INIT_SECTIONS 8

struct mach_header_64 {
    uint32_t magic;
    int32_t cputype;
    int32_t cpusubtype;
    uint32_t filetype;
    uint32_t ncmds;
    uint32_t sizeofcmds;
    uint32_t flags;
    uint32_t reserved;
};

struct segment_command_64 {
    uint32_t cmd;
    uint32_t cmdsize;
    char segname[16];
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t fileoff;
    uint64_t filesize;
    int32_t maxprot;
    int32_t initprot;
    uint32_t nsects;
    uint32_t flags;
};

struct section_64 {
    char sectname[16];
    char segname[16];
    uint64_t addr;
    uint64_t size;
    uint32_t offset;
    uint32_t align;
    uint32_t reloff;
    uint32_t nreloc;
    uint32_t flags;
    uint32_t reserved1;
    uint32_t reserved2;
    uint32_t reserved3;
};

struct dyld_info_command {
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t rebase_off;
    uint32_t rebase_size;
    uint32_t bind_off;
    uint32_t bind_size;
    uint32_t weak_bind_off;
    uint32_t weak_bind_size;
    uint32_t lazy_bind_off;
    uint32_t lazy_bind_size;
    uint32_t export_off;
    uint32_t export_size;
};

struct symtab_command {
    uint32_t cmd;
    uint32_t cmdsize;
    uint32_t symoff;
    uint32_t nsyms;
    uint32_t stroff;
    uint32_t strsize;
};

struct nlist_64 {
    uint32_t n_strx;
    uint8_t n_type;
    uint8_t n_sect;
    uint16_t n_desc;
    uint64_t n_value;
};

struct segment {
    char name[17];
    uint64_t vmaddr;
    uint64_t vmsize;
    uint64_t fileoff;
    uint64_t filesize;
    int32_t initprot;
    uint32_t flags;
};

struct init_section {
    uint64_t addr;
    uint64_t size;
    int offsets;
};

struct symbol {
    const char *name;
    uintptr_t address;
};

struct macho_image {
    uint8_t *base;
    size_t size;
    uint64_t min_vmaddr;
    int nsegments;
    struct segment segments[MAX_SEGMENTS];
    int ninit_sections;
    struct init_section init_sections[MAX_INIT_SECTIONS];
    struct symbol *symbols;
    size_t nsymbols;
    int initialized;
};

enum bind_kind { BIND_REGULAR, BIND_LAZY, BIND_WEAK };

static void fail(char *err, size_t errlen, const char *fmt, ...) {
    if (!err || !errlen) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
}

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

static int read_at(int fd, void *dst, size_t len, uint64_t off) {
    uint8_t *d = dst;
    while (len) {
        ssize_t n = pread(fd, d, len, (off_t)off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        d += n;
        len -= (size_t)n;
        off += (uint64_t)n;
    }
    return 0;
}

static int find_slice(int fd, uint64_t file_size, uint64_t *offset, uint64_t *size, char *err, size_t errlen) {
    uint8_t head[8];
    if (file_size < sizeof head || read_at(fd, head, sizeof head, 0)) {
        fail(err, errlen, "file is too short");
        return -1;
    }
    uint32_t magic = be32(head);
    if (magic == 0xcffaedfeu) {
        *offset = 0;
        *size = file_size;
        return 0;
    }
    if (magic != FAT_MAGIC && magic != FAT_MAGIC_64) {
        fail(err, errlen, "not a Mach-O file (magic %08x)", magic);
        return -1;
    }
    uint32_t count = be32(head + 4);
    size_t entry = magic == FAT_MAGIC ? 20 : 32;
    if (count == 0 || count > 64) {
        fail(err, errlen, "bad universal header (%u slices)", count);
        return -1;
    }
    uint8_t *table = malloc(count * entry);
    if (!table || read_at(fd, table, count * entry, 8)) {
        free(table);
        fail(err, errlen, "cannot read the universal header");
        return -1;
    }
    int found = 0;
    for (uint32_t i = 0; i < count && !found; i++) {
        const uint8_t *e = table + i * entry;
        int32_t cputype = (int32_t)be32(e);
        int32_t subtype = (int32_t)(be32(e + 4) & CPU_SUBTYPE_MASK);
        if (cputype != CPU_TYPE_ARM64 || subtype == CPU_SUBTYPE_ARM64E) continue;
        *offset = magic == FAT_MAGIC ? be32(e + 8) : be64(e + 8);
        *size = magic == FAT_MAGIC ? be32(e + 12) : be64(e + 16);
        found = 1;
    }
    free(table);
    if (!found) {
        fail(err, errlen, "no plain arm64 slice");
        return -1;
    }
    if (*offset > file_size || *size > file_size - *offset) {
        fail(err, errlen, "arm64 slice lies outside the file");
        return -1;
    }
    return 0;
}

static uint64_t uleb(const uint8_t **pp, const uint8_t *end, int *bad) {
    uint64_t v = 0;
    int shift = 0;
    const uint8_t *p = *pp;
    for (;;) {
        if (p >= end || shift > 63) {
            *bad = 1;
            break;
        }
        uint8_t b = *p++;
        v |= (uint64_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    *pp = p;
    return v;
}

static int64_t sleb(const uint8_t **pp, const uint8_t *end, int *bad) {
    int64_t v = 0;
    int shift = 0;
    uint8_t b = 0;
    const uint8_t *p = *pp;
    for (;;) {
        if (p >= end || shift > 63) {
            *bad = 1;
            break;
        }
        b = *p++;
        v |= (int64_t)(b & 0x7f) << shift;
        shift += 7;
        if (!(b & 0x80)) break;
    }
    if (shift < 64 && (b & 0x40)) v |= -((int64_t)1 << shift);
    *pp = p;
    return v;
}

static const uint8_t *linkedit(const macho_image *im, uint64_t off, uint64_t size) {
    for (int i = 0; i < im->nsegments; i++) {
        const struct segment *s = &im->segments[i];
        if (off >= s->fileoff && size <= s->filesize && off - s->fileoff <= s->filesize - size)
            return im->base + (s->vmaddr - im->min_vmaddr) + (off - s->fileoff);
    }
    return NULL;
}

static uint64_t *slot(const macho_image *im, int seg, uint64_t off) {
    if (seg < 0 || seg >= im->nsegments) return NULL;
    const struct segment *s = &im->segments[seg];
    if (off > s->vmsize || s->vmsize - off < 8) return NULL;
    return (uint64_t *)(im->base + (s->vmaddr - im->min_vmaddr) + off);
}

static int rebase(macho_image *im, const uint8_t *p, const uint8_t *end, char *err, size_t errlen) {
    const uint64_t slide = (uint64_t)(uintptr_t)im->base - im->min_vmaddr;
    int type = 0, seg = -1, bad = 0;
    uint64_t off = 0;
    while (p < end && !bad) {
        uint8_t b = *p++, op = b & 0xf0, imm = b & 0x0f;
        uint64_t count = 0, skip = 0;
        switch (op) {
        case 0x00:
            return 0;
        case 0x10:
            type = imm;
            continue;
        case 0x20:
            seg = imm;
            off = uleb(&p, end, &bad);
            continue;
        case 0x30:
            off += uleb(&p, end, &bad);
            continue;
        case 0x40:
            off += (uint64_t)imm * 8;
            continue;
        case 0x50:
            count = imm;
            break;
        case 0x60:
            count = uleb(&p, end, &bad);
            break;
        case 0x70:
            count = 1;
            skip = uleb(&p, end, &bad);
            break;
        case 0x80:
            count = uleb(&p, end, &bad);
            skip = uleb(&p, end, &bad);
            break;
        default:
            fail(err, errlen, "unknown rebase opcode %02x", b);
            return -1;
        }
        if (type != 1) {
            fail(err, errlen, "unsupported rebase type %d", type);
            return -1;
        }
        for (uint64_t i = 0; i < count && !bad; i++) {
            uint64_t *where = slot(im, seg, off);
            if (!where) {
                fail(err, errlen, "rebase outside segment %d at %llx", seg, (unsigned long long)off);
                return -1;
            }
            *where += slide;
            off += 8 + skip;
        }
    }
    if (bad) {
        fail(err, errlen, "truncated rebase info");
        return -1;
    }
    return 0;
}

static int bind(macho_image *im, const uint8_t *p, const uint8_t *end, enum bind_kind kind, macho_resolver resolve,
                void *ctx, char *err, size_t errlen) {
    const char *sym = NULL;
    int flags = 0, type = 1, seg = -1, bad = 0, ordinal = 0;
    int64_t addend = 0;
    uint64_t off = 0;
    while (p < end && !bad) {
        uint8_t b = *p++, op = b & 0xf0, imm = b & 0x0f;
        uint64_t count = 0, skip = 0;
        switch (op) {
        case 0x00:
            if (kind != BIND_LAZY) return 0;
            continue;
        case 0x10:
            ordinal = imm;
            continue;
        case 0x20:
            ordinal = (int)uleb(&p, end, &bad);
            continue;
        case 0x30:
            ordinal = imm ? (int)(int8_t)(0xf0 | imm) : 0;
            continue;
        case 0x40:
            flags = imm;
            sym = (const char *)p;
            while (p < end && *p) p++;
            if (p >= end) bad = 1;
            p++;
            continue;
        case 0x50:
            type = imm;
            continue;
        case 0x60:
            addend = sleb(&p, end, &bad);
            continue;
        case 0x70:
            seg = imm;
            off = uleb(&p, end, &bad);
            continue;
        case 0x80:
            off += uleb(&p, end, &bad);
            continue;
        case 0x90:
            count = 1;
            break;
        case 0xa0:
            count = 1;
            skip = uleb(&p, end, &bad);
            break;
        case 0xb0:
            count = 1;
            skip = (uint64_t)imm * 8;
            break;
        case 0xc0:
            count = uleb(&p, end, &bad);
            skip = uleb(&p, end, &bad);
            break;
        default:
            fail(err, errlen, "unsupported bind opcode %02x", b);
            return -1;
        }
        if (bad) break;
        if (!sym || type != 1) {
            fail(err, errlen, "malformed bind (type %d)", type);
            return -1;
        }
        void *target = NULL;
        if (ordinal == 0) target = macho_find(im, sym[0] == '_' ? sym + 1 : sym);
        if (!target) target = resolve(sym, ctx);
        for (uint64_t i = 0; i < count; i++) {
            uint64_t *where = slot(im, seg, off);
            if (!where) {
                fail(err, errlen, "bind of %s outside segment %d", sym, seg);
                return -1;
            }
            if (target)
                *where = (uint64_t)(uintptr_t)target + (uint64_t)addend;
            else if (kind == BIND_WEAK)
                ;
            else if (flags & BIND_SYMBOL_FLAGS_WEAK_IMPORT)
                *where = 0;
            else {
                fail(err, errlen, "unresolved import %s", sym);
                return -1;
            }
            off += 8 + skip;
        }
    }
    if (bad) {
        fail(err, errlen, "truncated bind info");
        return -1;
    }
    return 0;
}

static int by_name(const void *a, const void *b) {
    return strcmp(((const struct symbol *)a)->name, ((const struct symbol *)b)->name);
}

static int load_symbols(macho_image *im, const struct symtab_command *st, char *err, size_t errlen) {
    const struct nlist_64 *nl = (const struct nlist_64 *)linkedit(im, st->symoff, (uint64_t)st->nsyms * sizeof *nl);
    const char *strtab = (const char *)linkedit(im, st->stroff, st->strsize);
    if (!nl || !strtab) {
        fail(err, errlen, "symbol table lies outside the image");
        return -1;
    }
    im->symbols = calloc(st->nsyms ? st->nsyms : 1, sizeof *im->symbols);
    if (!im->symbols) {
        fail(err, errlen, "out of memory");
        return -1;
    }
    const uint64_t slide = (uint64_t)(uintptr_t)im->base - im->min_vmaddr;
    for (uint32_t i = 0; i < st->nsyms; i++) {
        const struct nlist_64 *n = &nl[i];
        if ((n->n_type & N_STAB) || (n->n_type & N_PEXT) || !(n->n_type & N_EXT) || (n->n_type & N_TYPE) != N_SECT)
            continue;
        if (n->n_strx >= st->strsize) continue;
        const char *name = strtab + n->n_strx;
        if (!memchr(name, 0, st->strsize - n->n_strx) || name[0] != '_') continue;
        im->symbols[im->nsymbols].name = name + 1;
        im->symbols[im->nsymbols].address = (uintptr_t)(n->n_value + slide);
        im->nsymbols++;
    }
    qsort(im->symbols, im->nsymbols, sizeof *im->symbols, by_name);
    return 0;
}

static void release(macho_image *im) {
    if (!im) return;
    if (im->base) munmap(im->base, im->size);
    free(im->symbols);
    free(im);
}

macho_image *macho_load(const char *path, macho_resolver resolve, void *ctx, char *err, size_t errlen) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fail(err, errlen, "cannot open %s: %s", path, strerror(errno));
        return NULL;
    }
    macho_image *im = calloc(1, sizeof *im);
    uint8_t *cmds = NULL;
    struct stat st;
    uint64_t slice = 0, slice_size = 0;
    if (!im || fstat(fd, &st) || find_slice(fd, (uint64_t)st.st_size, &slice, &slice_size, err, errlen)) goto out;

    struct mach_header_64 hdr;
    if (slice_size < sizeof hdr || read_at(fd, &hdr, sizeof hdr, slice)) {
        fail(err, errlen, "cannot read the Mach-O header");
        goto out;
    }
    if (hdr.magic != MH_MAGIC_64 || hdr.cputype != CPU_TYPE_ARM64 ||
        (hdr.cpusubtype & CPU_SUBTYPE_MASK) == CPU_SUBTYPE_ARM64E) {
        fail(err, errlen, "not a plain arm64 Mach-O (cpu %x/%x)", hdr.cputype, hdr.cpusubtype);
        goto out;
    }
    if (hdr.filetype != MH_BUNDLE && hdr.filetype != MH_DYLIB) {
        fail(err, errlen, "unsupported Mach-O file type %u", hdr.filetype);
        goto out;
    }
    if (hdr.sizeofcmds > slice_size - sizeof hdr || !(cmds = malloc(hdr.sizeofcmds)) ||
        read_at(fd, cmds, hdr.sizeofcmds, slice + sizeof hdr)) {
        fail(err, errlen, "cannot read the load commands");
        goto out;
    }

    struct dyld_info_command info = {0};
    struct symtab_command symtab = {0};
    int have_info = 0, have_symtab = 0;
    uint32_t pos = 0;
    for (uint32_t i = 0; i < hdr.ncmds; i++) {
        if (pos > hdr.sizeofcmds || hdr.sizeofcmds - pos < 8) {
            fail(err, errlen, "truncated load commands");
            goto out;
        }
        uint32_t cmd, size;
        memcpy(&cmd, cmds + pos, 4);
        memcpy(&size, cmds + pos + 4, 4);
        if (size < 8 || size > hdr.sizeofcmds - pos) {
            fail(err, errlen, "bad load command size");
            goto out;
        }
        const uint8_t *lc = cmds + pos;
        if (cmd == LC_SEGMENT_64) {
            struct segment_command_64 sc;
            if (size < sizeof sc) goto bad_cmd;
            memcpy(&sc, lc, sizeof sc);
            if (sc.nsects > (size - sizeof sc) / sizeof(struct section_64)) goto bad_cmd;
            if (im->nsegments == MAX_SEGMENTS) {
                fail(err, errlen, "too many segments");
                goto out;
            }
            struct segment *s = &im->segments[im->nsegments++];
            memcpy(s->name, sc.segname, 16);
            s->vmaddr = sc.vmaddr;
            s->vmsize = sc.vmsize;
            s->fileoff = sc.fileoff;
            s->filesize = sc.filesize;
            s->initprot = sc.initprot;
            s->flags = sc.flags;
            if (sc.filesize > sc.vmsize || sc.fileoff > slice_size || sc.filesize > slice_size - sc.fileoff) {
                fail(err, errlen, "segment %s lies outside the file", s->name);
                goto out;
            }
            for (uint32_t k = 0; k < sc.nsects; k++) {
                struct section_64 sect;
                memcpy(&sect, lc + sizeof sc + k * sizeof sect, sizeof sect);
                uint32_t stype = sect.flags & SECTION_TYPE;
                if (stype >= S_THREAD_LOCAL_REGULAR && stype <= S_THREAD_LOCAL_INIT_FUNCTION_POINTERS) {
                    fail(err, errlen, "thread-local variables are not supported");
                    goto out;
                }
                if (stype == S_MOD_INIT_FUNC_POINTERS || stype == S_INIT_FUNC_OFFSETS) {
                    if (im->ninit_sections == MAX_INIT_SECTIONS) {
                        fail(err, errlen, "too many initializer sections");
                        goto out;
                    }
                    struct init_section *is = &im->init_sections[im->ninit_sections++];
                    is->addr = sect.addr;
                    is->size = sect.size;
                    is->offsets = stype == S_INIT_FUNC_OFFSETS;
                }
            }
        } else if (cmd == LC_DYLD_INFO || cmd == LC_DYLD_INFO_ONLY) {
            if (size < sizeof info) goto bad_cmd;
            memcpy(&info, lc, sizeof info);
            have_info = 1;
        } else if (cmd == LC_SYMTAB) {
            if (size < sizeof symtab) goto bad_cmd;
            memcpy(&symtab, lc, sizeof symtab);
            have_symtab = 1;
        } else if (cmd == LC_DYLD_CHAINED_FIXUPS) {
            fail(err, errlen, "chained fixups are not supported");
            goto out;
        }
        pos += size;
        continue;
    bad_cmd:
        fail(err, errlen, "malformed load command %x", cmd);
        goto out;
    }
    if (!have_info || !have_symtab) {
        fail(err, errlen, "missing %s", have_info ? "LC_SYMTAB" : "LC_DYLD_INFO");
        goto out;
    }

    uint64_t lo = UINT64_MAX, hi = 0;
    for (int i = 0; i < im->nsegments; i++) {
        const struct segment *s = &im->segments[i];
        if (!s->vmsize || !strcmp(s->name, "__PAGEZERO")) continue;
        if (s->vmaddr < lo) lo = s->vmaddr;
        if (s->vmaddr + s->vmsize > hi) hi = s->vmaddr + s->vmsize;
    }
    if (lo >= hi) {
        fail(err, errlen, "no loadable segments");
        goto out;
    }
    const size_t page = (size_t)sysconf(_SC_PAGESIZE);
    im->min_vmaddr = lo;
    im->size = (size_t)((hi - lo + page - 1) & ~(uint64_t)(page - 1));
    void *base = mmap(NULL, im->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) {
        fail(err, errlen, "cannot map %zu bytes: %s", im->size, strerror(errno));
        goto out;
    }
    im->base = base;
    for (int i = 0; i < im->nsegments; i++) {
        const struct segment *s = &im->segments[i];
        if (!s->filesize || !strcmp(s->name, "__PAGEZERO")) continue;
        if (read_at(fd, im->base + (s->vmaddr - lo), s->filesize, slice + s->fileoff)) {
            fail(err, errlen, "cannot read segment %s", s->name);
            goto out;
        }
    }

    if (load_symbols(im, &symtab, err, errlen)) goto out;

    struct {
        uint32_t off, size;
        enum bind_kind kind;
    } tables[] = {
        {info.bind_off, info.bind_size, BIND_REGULAR},
        {info.lazy_bind_off, info.lazy_bind_size, BIND_LAZY},
        {info.weak_bind_off, info.weak_bind_size, BIND_WEAK},
    };
    if (info.rebase_size) {
        const uint8_t *p = linkedit(im, info.rebase_off, info.rebase_size);
        if (!p) {
            fail(err, errlen, "rebase info lies outside the image");
            goto out;
        }
        if (rebase(im, p, p + info.rebase_size, err, errlen)) goto out;
    }
    for (size_t t = 0; t < sizeof tables / sizeof tables[0]; t++) {
        if (!tables[t].size) continue;
        const uint8_t *p = linkedit(im, tables[t].off, tables[t].size);
        if (!p) {
            fail(err, errlen, "bind info lies outside the image");
            goto out;
        }
        if (bind(im, p, p + tables[t].size, tables[t].kind, resolve, ctx, err, errlen)) goto out;
    }

    for (int i = 0; i < im->nsegments; i++) {
        const struct segment *s = &im->segments[i];
        if (!s->vmsize || !strcmp(s->name, "__PAGEZERO")) continue;
        uint8_t *start = im->base + (s->vmaddr - lo);
        size_t len = (size_t)((s->vmsize + page - 1) & ~(uint64_t)(page - 1));
        int prot = 0;
        if (s->initprot & 1) prot |= PROT_READ;
        if ((s->initprot & 2) && !(s->flags & SG_READ_ONLY)) prot |= PROT_WRITE;
        if (s->initprot & 4) {
            prot |= PROT_EXEC;
            __builtin___clear_cache((char *)start, (char *)start + len);
        }
        if (mprotect(start, len, prot)) {
            fail(err, errlen, "cannot protect segment %s: %s", s->name, strerror(errno));
            goto out;
        }
    }

    free(cmds);
    close(fd);
    return im;

out:
    free(cmds);
    close(fd);
    release(im);
    return NULL;
}

int macho_initialize(macho_image *im, char *err, size_t errlen) {
    typedef void (*initializer)(int, const char **, const char **, const char **, const void *);
    static const char *argv[] = {"fmodstudio", NULL};
    static const char *envp[] = {NULL};
    static const char *apple[] = {NULL};
    if (im->initialized) return 0;
    im->initialized = 1;
    for (int i = 0; i < im->ninit_sections; i++) {
        const struct init_section *is = &im->init_sections[i];
        const uint8_t *p = im->base + (is->addr - im->min_vmaddr);
        size_t stride = is->offsets ? 4 : 8;
        for (uint64_t k = 0; k + stride <= is->size; k += stride) {
            uintptr_t fn;
            if (is->offsets) {
                uint32_t off;
                memcpy(&off, p + k, 4);
                fn = (uintptr_t)im->base + off;
            } else {
                uint64_t v;
                memcpy(&v, p + k, 8);
                fn = (uintptr_t)v;
            }
            if (fn < (uintptr_t)im->base || fn >= (uintptr_t)im->base + im->size) {
                fail(err, errlen, "initializer %p lies outside the image", (void *)fn);
                return -1;
            }
            ((initializer)fn)(1, argv, envp, apple, NULL);
        }
    }
    return 0;
}

void *macho_find(const macho_image *im, const char *name) {
    if (!im || !im->symbols) return NULL;
    struct symbol key = {name, 0};
    const struct symbol *s = bsearch(&key, im->symbols, im->nsymbols, sizeof key, by_name);
    return s ? (void *)s->address : NULL;
}

uintptr_t macho_base(const macho_image *im) { return (uintptr_t)im->base; }

size_t macho_size(const macho_image *im) { return im->size; }
