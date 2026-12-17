/*
 * Self-contained minimal readelf(1) replacement.
 * Primary kernel-build requirement: `readelf -rW FILE` (vDSO dynamic
 * relocation check).  Basic -h, -S, -l, -d, -s and -V output is also
 * provided for compatibility.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define EI_NIDENT 16
#define ELFCLASS32 1
#define ELFCLASS64 2
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHT_DYNAMIC 6
#define SHT_NOBITS 8
#define SHT_REL 9
#define SHT_DYNSYM 11
#define SHF_WRITE 1
#define SHF_ALLOC 2
#define SHF_EXECINSTR 4
#define SHN_UNDEF 0
#define SHN_ABS 0xfff1
#define SHN_COMMON 0xfff2

typedef struct {
    uint32_t sh_name, sh_type;
    uint64_t sh_flags, sh_addr, sh_offset, sh_size;
    uint32_t sh_link, sh_info;
    uint64_t sh_addralign, sh_entsize;
    char *name;
} Sec;

static void die(const char *m) { fprintf(stderr, "readelf: %s\n", m); exit(1); }
static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) die("out of memory"); return p; }
static uint16_t le16(const void *p) { const uint8_t *b = p; return (uint16_t)(b[0] | (b[1] << 8)); }
static uint32_t le32(const void *p) { const uint8_t *b = p; return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24); }
static uint64_t le64(const void *p) { return (uint64_t)le32(p) | ((uint64_t)le32((const uint8_t *)p + 4) << 32); }

static uint8_t *read_file(const char *path, size_t *len) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    size_t cap = 8192, n = 0;
    uint8_t *buf = xmalloc(cap);
    for (;;) {
        if (n == cap) { cap *= 2; buf = realloc(buf, cap); if (!buf) { close(fd); return NULL; } }
        ssize_t r = read(fd, buf + n, cap - n);
        if (r < 0) { if (errno == EINTR) continue; close(fd); free(buf); return NULL; }
        if (r == 0) break;
        n += (size_t)r;
    }
    close(fd);
    *len = n;
    return buf;
}

static const char *reloc_name(uint16_t machine, uint32_t t) {
    if (machine == 62) { /* EM_X86_64 */
        switch (t) {
        case 0: return "R_X86_64_NONE";
        case 1: return "R_X86_64_64";
        case 2: return "R_X86_64_PC32";
        case 3: return "R_X86_64_GOT32";
        case 4: return "R_X86_64_PLT32";
        case 5: return "R_X86_64_COPY";
        case 6: return "R_X86_64_GLOB_DAT";
        case 7: return "R_X86_64_JUMP_SLOT";
        case 8: return "R_X86_64_RELATIVE";
        case 9: return "R_X86_64_GOTPCREL";
        case 10: return "R_X86_64_32";
        case 11: return "R_X86_64_32S";
        case 12: return "R_X86_64_16";
        case 13: return "R_X86_64_PC16";
        case 14: return "R_X86_64_8";
        case 15: return "R_X86_64_PC8";
        case 16: return "R_X86_64_DTPMOD64";
        case 17: return "R_X86_64_DTPOFF64";
        case 18: return "R_X86_64_TPOFF64";
        case 19: return "R_X86_64_TLSGD";
        case 20: return "R_X86_64_TLSLD";
        case 21: return "R_X86_64_DTPOFF32";
        case 22: return "R_X86_64_GOTTPOFF";
        case 23: return "R_X86_64_TPOFF32";
        case 24: return "R_X86_64_PC64";
        case 25: return "R_X86_64_GOTOFF64";
        case 26: return "R_X86_64_GOTPC32";
        case 27: return "R_X86_64_GOT64";
        case 28: return "R_X86_64_GOTPCREL64";
        case 29: return "R_X86_64_GOTPC64";
        case 30: return "R_X86_64_GOTPLT64";
        case 31: return "R_X86_64_PLTOFF64";
        case 32: return "R_X86_64_SIZE32";
        case 33: return "R_X86_64_SIZE64";
        case 34: return "R_X86_64_GOTPC32_TLSDESC";
        case 35: return "R_X86_64_TLSDESC_CALL";
        case 36: return "R_X86_64_TLSDESC";
        case 37: return "R_X86_64_IRELATIVE";
        case 38: return "R_X86_64_RELATIVE64";
        case 41: return "R_X86_64_GOTPCRELX";
        case 42: return "R_X86_64_REX_GOTPCRELX";
        case 43: return "R_X86_64_CODE_4_GOTPCRELX";
        }
    } else if (machine == 3) { /* EM_386 */
        switch (t) {
        case 0: return "R_386_NONE";
        case 1: return "R_386_32";
        case 2: return "R_386_PC32";
        case 3: return "R_386_GOT32";
        case 4: return "R_386_PLT32";
        case 5: return "R_386_COPY";
        case 6: return "R_386_GLOB_DAT";
        case 7: return "R_386_JMP_SLOT";
        case 8: return "R_386_RELATIVE";
        case 9: return "R_386_GOTOFF";
        case 10: return "R_386_GOTPC";
        case 11: return "R_386_32PLT";
        case 14: return "R_386_TLS_TPOFF";
        case 15: return "R_386_TLS_IE";
        case 16: return "R_386_TLS_GOTIE";
        case 17: return "R_386_TLS_LE";
        case 18: return "R_386_TLS_GD";
        case 19: return "R_386_TLS_LDM";
        case 20: return "R_386_16";
        case 21: return "R_386_PC16";
        case 22: return "R_386_8";
        case 23: return "R_386_PC8";
        case 42: return "R_386_IRELATIVE";
        }
    }
    static char buf[64];
    snprintf(buf, sizeof buf, "R_%s_%u", machine == 62 ? "X86_64" : (machine == 3 ? "386" : "UNKNOWN"), t);
    return buf;
}

static const char *dyn_tag_name(int64_t tag) {
    switch (tag) {
    case 0: return "NULL"; case 1: return "NEEDED"; case 2: return "PLTRELSZ";
    case 3: return "PLTGOT"; case 4: return "HASH"; case 5: return "STRTAB";
    case 6: return "SYMTAB"; case 7: return "RELA"; case 8: return "RELASZ";
    case 9: return "RELAENT"; case 10: return "STRSZ"; case 11: return "SYMENT";
    case 12: return "INIT"; case 13: return "FINI"; case 14: return "SONAME";
    case 15: return "RPATH"; case 16: return "SYMBOLIC"; case 17: return "REL";
    case 18: return "RELSZ"; case 19: return "RELENT"; case 20: return "PLTREL";
    case 22: return "TEXTREL"; case 23: return "JMPREL"; case 30: return "FLAGS";
    case 0x6ffffef5: return "GNU_HASH";
    case 0x6ffffff0: return "VERSYM";
    case 0x6ffffffc: return "VERDEF";
    case 0x6ffffffd: return "VERDEFNUM";
    default: break;
    }
    static char b[48]; snprintf(b, sizeof b, "0x%llx", (unsigned long long)tag);
    return b;
}

int main(int argc, char **argv) {
    int opt_r = 0, opt_h = 0, opt_S = 0, opt_l = 0, opt_d = 0, opt_s = 0, opt_n = 0, opt_W = 0;
    const char *path = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] == '-' && a[1]) {
            if (strcmp(a, "--relocs") == 0) opt_r = 1;
            else if (strcmp(a, "--file-header") == 0) opt_h = 1;
            else if (strcmp(a, "--section-headers") == 0 || strcmp(a, "--sections") == 0) opt_S = 1;
            else if (strcmp(a, "--program-headers") == 0 || strcmp(a, "--segments") == 0) opt_l = 1;
            else if (strcmp(a, "--dynamic") == 0) opt_d = 1;
            else if (strcmp(a, "--symbols") == 0 || strcmp(a, "--syms") == 0) opt_s = 1;
            else if (strcmp(a, "--notes") == 0) opt_n = 1;
            else if (strcmp(a, "--wide") == 0) opt_W = 1;
            else if (strcmp(a, "--version") == 0) { printf("GNU readelf (GNU Binutils) 2.44\n"); return 0; }
            else {
                for (const char *p = a + 1; *p; p++) {
                    if (*p == 'r') opt_r = 1;
                    else if (*p == 'h') opt_h = 1;
                    else if (*p == 'S') opt_S = 1;
                    else if (*p == 'l') opt_l = 1;
                    else if (*p == 'd') opt_d = 1;
                    else if (*p == 's') opt_s = 1;
                    else if (*p == 'n') opt_n = 1;
                    else if (*p == 'W' || *p == 'w') opt_W = 1;
                    else if (*p == 'a') { opt_h = opt_S = opt_l = opt_r = opt_s = opt_d = 1; }
                    else if (*p == 'V') {}
                    else { fprintf(stderr, "readelf: unknown option '%s'\n", a); return 1; }
                }
            }
        } else {
            path = a;
        }
    }
    (void)opt_W;
    if (!path) { fprintf(stderr, "usage: readelf [options] file\n"); return 1; }
    size_t len = 0;
    uint8_t *d = read_file(path, &len);
    if (!d) { fprintf(stderr, "readelf: '%s': %s\n", path, strerror(errno)); return 1; }
    if (len < 52 || d[0] != 0x7f || d[1] != 'E' || d[2] != 'L' || d[3] != 'F') {
        fprintf(stderr, "readelf: Error: Not an ELF file - it has the wrong magic bytes at the start\n");
        return 1;
    }
    int is64 = d[4] == ELFCLASS64;
    uint16_t e_type = le16(d + 16), machine = le16(d + 18);
    uint64_t e_entry = is64 ? le64(d + 24) : le32(d + 24);
    uint64_t e_phoff = is64 ? le64(d + 32) : le32(d + 28);
    uint64_t e_shoff = is64 ? le64(d + 40) : le32(d + 32);
    uint16_t e_ehsize = le16(d + (is64 ? 52 : 40));
    uint16_t e_phentsize = le16(d + (is64 ? 54 : 42));
    uint16_t e_phnum = le16(d + (is64 ? 56 : 44));
    uint16_t e_shentsize = le16(d + (is64 ? 58 : 46));
    uint16_t e_shnum = le16(d + (is64 ? 60 : 48));
    uint16_t e_shstrndx = le16(d + (is64 ? 62 : 50));
    if (opt_h) {
        printf("ELF Header:\n");
        printf("  Class:                             ELF%d\n", is64 ? 64 : 32);
        printf("  Data:                              2's complement, little endian\n");
        printf("  Type:                              %s\n", e_type == 2 ? "EXEC (Executable file)" :
               (e_type == 3 ? "DYN (Shared object file)" : (e_type == 1 ? "REL (Relocatable file)" : "OTHER")));
        printf("  Machine:                           %s\n", machine == 62 ? "Advanced Micro Devices X86-64" : "Intel 80386");
        printf("  Entry point address:               0x%llx\n", (unsigned long long)e_entry);
        printf("  Start of program headers:          %llu (bytes into file)\n", (unsigned long long)e_phoff);
        printf("  Start of section headers:          %llu (bytes into file)\n", (unsigned long long)e_shoff);
        printf("  Size of this header:               %u (bytes)\n", e_ehsize);
        printf("  Size of program headers:           %u (bytes)\n", e_phentsize);
        printf("  Number of program headers:         %u\n", e_phnum);
        printf("  Size of section headers:           %u (bytes)\n", e_shentsize);
        printf("  Number of section headers:         %u\n", e_shnum);
        printf("  Section header string table index: %u\n", e_shstrndx);
    }
    Sec *secs = NULL;
    const char *shstr = NULL;
    if (e_shoff && e_shnum && e_shoff + (uint64_t)e_shnum * e_shentsize <= len) {
        secs = xmalloc(e_shnum * sizeof(Sec));
        for (uint32_t i = 0; i < e_shnum; i++) {
            const uint8_t *sh = d + e_shoff + (uint64_t)i * e_shentsize;
            Sec *s = &secs[i];
            s->sh_name = le32(sh); s->sh_type = le32(sh + 4);
            if (is64) {
                s->sh_flags = le64(sh + 8); s->sh_addr = le64(sh + 16);
                s->sh_offset = le64(sh + 24); s->sh_size = le64(sh + 32);
                s->sh_link = le32(sh + 40); s->sh_info = le32(sh + 44);
                s->sh_addralign = le64(sh + 48); s->sh_entsize = le64(sh + 56);
            } else {
                s->sh_flags = le32(sh + 8); s->sh_addr = le32(sh + 12);
                s->sh_offset = le32(sh + 16); s->sh_size = le32(sh + 20);
                s->sh_link = le32(sh + 24); s->sh_info = le32(sh + 28);
                s->sh_addralign = le32(sh + 32); s->sh_entsize = le32(sh + 36);
            }
            s->name = (char *)"";
        }
        if (e_shstrndx < e_shnum) {
            Sec *ss = &secs[e_shstrndx];
            if (ss->sh_offset + ss->sh_size <= len) {
                shstr = (const char *)(d + ss->sh_offset);
                for (uint32_t i = 0; i < e_shnum; i++) {
                    if (secs[i].sh_name < ss->sh_size)
                        secs[i].name = (char *)(shstr + secs[i].sh_name);
                }
            }
        }
    }
    if (opt_S && secs) {
        printf("There are %u section headers, starting at offset 0x%llx:\n\n", e_shnum, (unsigned long long)e_shoff);
        printf("Section Headers:\n  [Nr] Name              Type            Address          Off    Size   ES Flg Lk Inf Al\n");
        for (uint32_t i = 0; i < e_shnum; i++) {
            Sec *s = &secs[i];
            printf("  [%2u] %-17s %-15x %016llx %06llx %06llx %02llx %3s %2u %3u %2llu\n",
                   i, s->name, s->sh_type, (unsigned long long)s->sh_addr,
                   (unsigned long long)s->sh_offset, (unsigned long long)s->sh_size,
                   (unsigned long long)s->sh_entsize,
                   (s->sh_flags & SHF_ALLOC) ? ((s->sh_flags & SHF_EXECINSTR) ? "AX" : ((s->sh_flags & SHF_WRITE) ? "WA" : "A")) : "",
                   s->sh_link, s->sh_info, (unsigned long long)s->sh_addralign);
        }
    }
    if (opt_l && e_phoff && e_phnum && e_phoff + (uint64_t)e_phnum * e_phentsize <= len) {
        printf("\nElf file type is %s\n", e_type == 3 ? "DYN" : (e_type == 2 ? "EXEC" : "REL"));
        printf("Entry point 0x%llx\nThere are %u program headers, starting at offset %llu\n\n",
               (unsigned long long)e_entry, e_phnum, (unsigned long long)e_phoff);
        printf("Program Headers:\n  Type           Offset   VirtAddr           PhysAddr           FileSiz  MemSiz   Flg Align\n");
        for (uint32_t i = 0; i < e_phnum; i++) {
            const uint8_t *ph = d + e_phoff + (uint64_t)i * e_phentsize;
            uint32_t p_type = le32(ph);
            uint32_t p_flags = is64 ? le32(ph + 4) : le32(ph + 24);
            uint64_t p_offset = is64 ? le64(ph + 8) : le32(ph + 4);
            uint64_t p_vaddr = is64 ? le64(ph + 16) : le32(ph + 8);
            uint64_t p_paddr = is64 ? le64(ph + 24) : le32(ph + 12);
            uint64_t p_filesz = is64 ? le64(ph + 32) : le32(ph + 16);
            uint64_t p_memsz = is64 ? le64(ph + 40) : le32(ph + 20);
            uint64_t p_align = is64 ? le64(ph + 48) : le32(ph + 28);
            const char *tn = p_type == 1 ? "LOAD" : p_type == 2 ? "DYNAMIC" : p_type == 4 ? "NOTE" :
                             p_type == 0x6474e550 ? "GNU_EH_FRAME" : p_type == 0x6474e551 ? "GNU_STACK" :
                             p_type == 3 ? "INTERP" : "OTHER";
            printf("  %-14s 0x%06llx 0x%016llx 0x%016llx 0x%06llx 0x%06llx %c%c%c 0x%llx\n",
                   tn, (unsigned long long)p_offset, (unsigned long long)p_vaddr,
                   (unsigned long long)p_paddr, (unsigned long long)p_filesz,
                   (unsigned long long)p_memsz,
                   (p_flags & 4) ? 'R' : ' ', (p_flags & 2) ? 'W' : ' ', (p_flags & 1) ? 'E' : ' ',
                   (unsigned long long)p_align);
        }
    }
    if (opt_d && secs) {
        for (uint32_t i = 0; i < e_shnum; i++) {
            if (secs[i].sh_type != SHT_DYNAMIC) continue;
            size_t esz = secs[i].sh_entsize ? (size_t)secs[i].sh_entsize : (is64 ? 16 : 8);
            size_t n = (size_t)(secs[i].sh_size / esz);
            printf("\nDynamic section at offset 0x%llx contains %zu entries:\n", (unsigned long long)secs[i].sh_offset, n);
            printf("  Tag        Type                         Name/Value\n");
            for (size_t k = 0; k < n && secs[i].sh_offset + (k + 1) * esz <= len; k++) {
                const uint8_t *p = d + secs[i].sh_offset + k * esz;
                int64_t tag = is64 ? (int64_t)le64(p) : (int32_t)le32(p);
                uint64_t val = is64 ? le64(p + 8) : le32(p + 4);
                printf(" 0x%016llx (%s) 0x%llx\n", (unsigned long long)tag, dyn_tag_name(tag), (unsigned long long)val);
            }
        }
    }
    if (opt_s && secs) {
        for (uint32_t i = 0; i < e_shnum; i++) {
            if (secs[i].sh_type != SHT_SYMTAB && secs[i].sh_type != SHT_DYNSYM) continue;
            if (secs[i].sh_link >= e_shnum) continue;
            /* Both tables must lie inside the file: a corrupt sh_size
               would otherwise walk past the mapped buffer. */
            if (secs[i].sh_offset > len ||
                secs[i].sh_size > len - secs[i].sh_offset) continue;
            Sec *str = &secs[secs[i].sh_link];
            if (str->sh_offset > len ||
                str->sh_size > len - str->sh_offset) continue;
            const char *st = (const char *)(d + str->sh_offset);
            size_t esz = secs[i].sh_entsize ? (size_t)secs[i].sh_entsize : (is64 ? 24 : 16);
            size_t n = (size_t)(secs[i].sh_size / esz);
            printf("\nSymbol table '%s' contains %zu entries:\n", secs[i].name, n);
            for (size_t k = 0; k < n; k++) {
                const uint8_t *p = d + secs[i].sh_offset + k * esz;
                uint32_t name = le32(p);
                uint64_t val = is64 ? le64(p + 8) : le32(p + 4);
                uint64_t sz = is64 ? le64(p + 16) : le32(p + 8);
                uint8_t info = is64 ? p[4] : p[12];
                uint16_t shndx = is64 ? le16(p + 6) : le16(p + 14);
                const char *nm = (name < str->sh_size) ? st + name : "";
                printf(" %4zu: %016llx %6llu %-7s %-6s %-4s %4u %s\n",
                       k, (unsigned long long)val, (unsigned long long)sz,
                       (info & 0xf) == 1 ? "OBJECT" : (info & 0xf) == 2 ? "FUNC" : (info & 0xf) == 3 ? "SECTION" : (info & 0xf) == 4 ? "FILE" : "NOTYPE",
                       (info >> 4) == 1 ? "GLOBAL" : ((info >> 4) == 2 ? "WEAK" : "LOCAL"),
                       "DEFAULT", shndx, nm);
            }
        }
    }
    if (opt_r && secs) {
        int any = 0;
        for (uint32_t i = 0; i < e_shnum; i++) {
            Sec *rs = &secs[i];
            if (rs->sh_type != SHT_REL && rs->sh_type != SHT_RELA) continue;
            any = 1;
            int rela = rs->sh_type == SHT_RELA;
            size_t esz = rs->sh_entsize ? (size_t)rs->sh_entsize :
                         (is64 ? (rela ? 24 : 16) : (rela ? 12 : 8));
            size_t n = (size_t)(rs->sh_size / esz);
            printf("\nRelocation section '%s' at offset 0x%llx contains %zu entries:\n",
                   rs->name, (unsigned long long)rs->sh_offset, n);
            if (rela) printf("    Offset             Info             Type               Symbol's Value  Symbol's Name + Addend\n");
            else printf(" Offset     Info    Type            Sym. Value  Symbol's Name\n");
            /* resolve symbol table */
            const char *symstr = NULL;
            size_t symstrsz = 0, symentsz = is64 ? 24 : 16;
            uint64_t symoff = 0, symcount = 0;
            if (rs->sh_link < e_shnum) {
                Sec *sym = &secs[rs->sh_link];
                symoff = sym->sh_offset;
                symentsz = sym->sh_entsize ? (size_t)sym->sh_entsize : symentsz;
                symcount = sym->sh_size / symentsz;
                if (sym->sh_link < e_shnum) {
                    Sec *str = &secs[sym->sh_link];
                    if (str->sh_offset + str->sh_size <= len) {
                        symstr = (const char *)(d + str->sh_offset);
                        symstrsz = (size_t)str->sh_size;
                    }
                }
            }
            for (size_t k = 0; k < n; k++) {
                uint64_t off = rs->sh_offset + k * esz;
                if (off + esz > len) break;
                const uint8_t *p = d + off;
                uint64_t r_offset, r_info;
                int64_t r_addend = 0;
                if (is64) {
                    r_offset = le64(p); r_info = le64(p + 8);
                    if (rela) r_addend = (int64_t)le64(p + 16);
                } else {
                    r_offset = le32(p); r_info = le32(p + 4);
                    if (rela) r_addend = (int32_t)le32(p + 8);
                }
                uint32_t symi = is64 ? (uint32_t)(r_info >> 32) : (uint32_t)(r_info >> 8);
                uint32_t type = is64 ? (uint32_t)r_info : (uint32_t)(r_info & 0xff);
                uint64_t sval = 0;
                const char *sname = "";
                if (symi < symcount && symoff + (uint64_t)(symi + 1) * symentsz <= len) {
                    const uint8_t *sp = d + symoff + symi * symentsz;
                    uint32_t sn = le32(sp);
                    sval = is64 ? le64(sp + 8) : le32(sp + 4);
                    if (symstr && sn < symstrsz) sname = symstr + sn;
                }
                const char *tn = reloc_name(machine, type);
                if (is64) {
                    if (rela) {
                        if (r_addend < 0)
                            printf("%016llx  %016llx %-22s %016llx %s - %llx\n",
                                   (unsigned long long)r_offset, (unsigned long long)r_info,
                                   tn, (unsigned long long)sval, sname, (unsigned long long)(-r_addend));
                        else
                            printf("%016llx  %016llx %-22s %016llx %s + %llx\n",
                                   (unsigned long long)r_offset, (unsigned long long)r_info,
                                   tn, (unsigned long long)sval, sname, (unsigned long long)r_addend);
                    } else {
                        printf("%016llx  %016llx %-22s %016llx %s\n",
                               (unsigned long long)r_offset, (unsigned long long)r_info,
                               tn, (unsigned long long)sval, sname);
                    }
                } else {
                    if (rela)
                        printf("%08llx  %08llx %-20s %08llx %s %+d\n",
                               (unsigned long long)r_offset, (unsigned long long)r_info,
                               tn, (unsigned long long)sval, sname, (int)r_addend);
                    else
                        printf("%08llx  %08llx %-20s %08llx %s\n",
                               (unsigned long long)r_offset, (unsigned long long)r_info,
                               tn, (unsigned long long)sval, sname);
                }
            }
        }
        if (!any) printf("\nThere are no relocations in this file.\n");
    }
    if (!opt_r && !opt_h && !opt_S && !opt_l && !opt_d && !opt_s) {
        printf("readelf: no operation selected\n");
    }
    free(secs);
    free(d);
    return 0;
}
