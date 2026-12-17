/* Minimal newc cpio writer for the container demo's boot smoke initramfs.
 *
 * The no-compiler container has no host C compiler, so it cannot build the
 * kernel tree's usr/gen_init_cpio at runtime.  The image builder compiles
 * this small static helper instead; it writes the fixed device nodes and
 * the two prebuilt smoke binaries that tools/boot/init.c expects.
 *
 *   gen_init_cpio <output.cpio> <init-binary> <hello-binary>
 *
 * The archive layout matches tools/mk-initramfs.sh: /dev nodes, /proc,
 * /sys, /tmp, /bin, /init and /bin/hello.  Entries are uid/gid 0 with
 * mtime 0, and all names are relative (no leading slash), as the kernel's
 * initramfs loader expects.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NEWC_MAGIC "070701"
#define PAD4(n) ((4 - ((n) % 4)) % 4)

static unsigned long next_ino = 1;

static void
put_field(char *dst, unsigned long value)
{
	char tmp[9];

	if (snprintf(tmp, sizeof tmp, "%08lx", value) != 8) {
		fprintf(stderr, "gen_init_cpio: header field overflow\n");
		exit(1);
	}
	memcpy(dst, tmp, 8); /* newc fields are exactly 8 bytes, no NUL */
}

static void
write_entry(FILE *out, const char *name, unsigned long mode,
            unsigned long size, unsigned long rdevmajor,
            unsigned long rdevminor, unsigned long nlink)
{
	char hdr[111];
	size_t namesize = strlen(name) + 1;
	/* The next newc header must start on a 4-byte boundary, so the
	 * padding depends on the fixed 110-byte header plus the name. */
	unsigned long pad = (4 - ((110 + namesize) % 4)) % 4;

	memcpy(hdr, NEWC_MAGIC, 6);
	put_field(hdr + 6, next_ino++);
	put_field(hdr + 14, mode);
	put_field(hdr + 22, 0);          /* uid */
	put_field(hdr + 30, 0);          /* gid */
	put_field(hdr + 38, nlink);
	put_field(hdr + 46, 0);          /* mtime */
	put_field(hdr + 54, size);
	put_field(hdr + 62, 0);          /* devmajor */
	put_field(hdr + 70, 0);          /* devminor */
	put_field(hdr + 78, rdevmajor);
	put_field(hdr + 86, rdevminor);
	put_field(hdr + 94, namesize);
	put_field(hdr + 102, 0);         /* check */
	if (fwrite(hdr, 1, 110, out) != 110 ||
	    fwrite(name, 1, namesize, out) != namesize ||
	    fwrite("", 1, pad, out) != pad) {
		fprintf(stderr, "gen_init_cpio: write failed: %s\n",
		        strerror(errno));
		exit(1);
	}
}

static void
write_file(FILE *out, const char *name, const char *path, unsigned long mode)
{
	struct stat st;
	FILE *in;
	char buf[16384];
	size_t n;
	unsigned long pad;

	if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
		fprintf(stderr, "gen_init_cpio: %s: not a regular file\n", path);
		exit(1);
	}
	pad = PAD4((unsigned long)st.st_size);
	write_entry(out, name, mode, (unsigned long)st.st_size, 0, 0, 1);
	in = fopen(path, "rb");
	if (!in) {
		fprintf(stderr, "gen_init_cpio: %s: %s\n", path, strerror(errno));
		exit(1);
	}
	while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
		if (fwrite(buf, 1, n, out) != n) {
			fprintf(stderr, "gen_init_cpio: %s: write failed\n", path);
			exit(1);
		}
	}
	if (ferror(in)) {
		fprintf(stderr, "gen_init_cpio: %s: read failed\n", path);
		exit(1);
	}
	fclose(in);
	if (pad && fwrite("", 1, pad, out) != pad) {
		fprintf(stderr, "gen_init_cpio: write failed\n");
		exit(1);
	}
}

int
main(int argc, char **argv)
{
	FILE *out;

	if (argc != 4) {
		fprintf(stderr, "usage: %s <output.cpio> <init> <hello>\n",
		        argv[0]);
		return 2;
	}
	out = fopen(argv[1], "wb");
	if (!out) {
		fprintf(stderr, "gen_init_cpio: %s: %s\n", argv[1],
		        strerror(errno));
		return 1;
	}

	/* Directories: S_IFDIR | 0755 (1777 for /tmp). */
	write_entry(out, "dev", 0040755, 0, 0, 0, 2);
	write_entry(out, "proc", 0040755, 0, 0, 0, 2);
	write_entry(out, "sys", 0040755, 0, 0, 0, 2);
	write_entry(out, "tmp", 0041777, 0, 0, 0, 2);
	write_entry(out, "bin", 0040755, 0, 0, 0, 2);

	/* Character devices: S_IFCHR | 0600 (0666 for null/zero). */
	write_entry(out, "dev/console", 0020600, 0, 5, 1, 1);
	write_entry(out, "dev/ttyS0", 0020600, 0, 4, 64, 1);
	write_entry(out, "dev/null", 0020666, 0, 1, 3, 1);
	write_entry(out, "dev/zero", 0020666, 0, 1, 5, 1);

	/* Executables: S_IFREG | 0755. */
	write_file(out, "init", argv[2], 0100755);
	write_file(out, "bin/hello", argv[3], 0100755);

	/* Trailer. */
	write_entry(out, "TRAILER!!!", 0, 0, 0, 0, 1);
	if (fclose(out) != 0) {
		fprintf(stderr, "gen_init_cpio: %s: %s\n", argv[1],
		        strerror(errno));
		return 1;
	}
	return 0;
}
