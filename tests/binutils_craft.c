/* Test fixture generator for the replacement objcopy's --prefix-symbols
 * bounds hardening (see tests/self-test.sh).
 *
 *   binutils_craft dup    IN OUT   point every .symtab entry at the
 *                                  longest string in the linked .strtab
 *                                  (duplicate st_name offsets make a
 *                                  capacity guess overflow)
 *   binutils_craft bounds IN OUT   set .symtab sh_size past the end of
 *                                  the file
 *
 * ELF64 little-endian input only, which is what the test assembles.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t le64(const uint8_t *p)
{
	return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static void w32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void w64(uint8_t *p, uint64_t v)
{
	w32(p, (uint32_t)v); w32(p + 4, (uint32_t)(v >> 32));
}

struct shdr {
	uint64_t off;
	uint32_t type, link;
	uint64_t sh_off, sh_size, ent;
};

static uint8_t *slurp(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
	long n = ftell(f);
	if (n < 0) { fclose(f); return NULL; }
	rewind(f);
	uint8_t *b = malloc((size_t)n + 1);
	if (!b) { fclose(f); return NULL; }
	if (fread(b, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(b); return NULL; }
	fclose(f);
	*len = (size_t)n;
	return b;
}

int main(int argc, char **argv)
{
	if (argc != 4) {
		fprintf(stderr, "usage: binutils_craft dup|bounds IN OUT\n");
		return 2;
	}
	size_t len = 0;
	uint8_t *d = slurp(argv[2], &len);
	if (!d) { fprintf(stderr, "craft: cannot read %s\n", argv[2]); return 1; }
	if (len < 64 || memcmp(d, "\177ELF", 4) != 0 || d[4] != 2) {
		fprintf(stderr, "craft: %s is not ELF64\n", argv[2]);
		return 1;
	}
	uint64_t shoff = le64(d + 40);
	uint16_t shentsize = le16(d + 58), shnum = le16(d + 60);
	if (!shoff || shentsize < 64 || shoff + (uint64_t)shnum * shentsize > len) {
		fprintf(stderr, "craft: bad section table\n");
		return 1;
	}
	int symidx = -1;
	for (int i = 0; i < shnum; i++) {
		const uint8_t *sh = d + shoff + (uint64_t)i * shentsize;
		if (le32(sh + 4) == 2 /* SHT_SYMTAB */) { symidx = i; break; }
	}
	if (symidx < 0) { fprintf(stderr, "craft: no .symtab\n"); return 1; }
	uint8_t *symsh = d + shoff + (uint64_t)symidx * shentsize;
	uint32_t symlink = le32(symsh + 40);
	if (symlink >= shnum) { fprintf(stderr, "craft: bad .symtab link\n"); return 1; }
	const uint8_t *strsh = d + shoff + (uint64_t)symlink * shentsize;
	uint64_t stroff = le64(strsh + 24), strsize = le64(strsh + 32);
	uint64_t symoff = le64(symsh + 24), symsize = le64(symsh + 32);
	uint64_t esz = le64(symsh + 56) ? le64(symsh + 56) : 24;

	if (strcmp(argv[1], "bounds") == 0) {
		w64(symsh + 32, 0x10000000ULL);
	} else if (strcmp(argv[1], "dup") == 0) {
		if (stroff + strsize > len || symoff + symsize > len) {
			fprintf(stderr, "craft: tables out of range\n");
			return 1;
		}
		const uint8_t *str = d + stroff;
		size_t best = 0, bestlen = 0, pos = 1;
		while (pos < strsize) {
			size_t end = pos;
			while (end < strsize && str[end] != 0) end++;
			if (end - pos + 1 > bestlen + 1) { best = pos; bestlen = end - pos; }
			if (end >= strsize) break;
			pos = end + 1;
		}
		if (bestlen == 0) { fprintf(stderr, "craft: no symbol names\n"); return 1; }
		size_t nsym = (size_t)(symsize / esz);
		for (size_t k = 1; k < nsym; k++)
			w32(d + symoff + k * esz, (uint32_t)best);
	} else {
		fprintf(stderr, "craft: unknown mode '%s'\n", argv[1]);
		return 2;
	}
	FILE *out = fopen(argv[3], "wb");
	if (!out) { fprintf(stderr, "craft: cannot write %s\n", argv[3]); return 1; }
	if (fwrite(d, 1, len, out) != len) { fclose(out); return 1; }
	fclose(out);
	free(d);
	return 0;
}
