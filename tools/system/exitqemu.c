/*
 * Shut down the QEMU test system deterministically.
 *
 * Writes 0x10 to the isa-debug-exit device at I/O port 0xf4, which makes
 * QEMU terminate with host status 33.  Falls back to halt/poweroff when the
 * device is not present or iopl() is unavailable.
 *
 * Built with tools/musl-cc and shipped as /sbin/cproc-exit in the
 * cproc-built initramfs, so the guest userland stays gcc/clang-free.
 */
#include <sys/io.h>
#include <sys/reboot.h>
#include <unistd.h>

int
main(void)
{
	if (iopl(3) == 0) {
		outl(0x10, 0xf4);
		/* Fall through if isa-debug-exit is not attached. */
	}
	sync();
	reboot(RB_POWER_OFF);
	reboot(RB_HALT_SYSTEM);
	for (;;)
		pause();
	return 0;
}
