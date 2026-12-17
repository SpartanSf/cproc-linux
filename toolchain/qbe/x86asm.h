/* Shared selectors for cproc-linux native inline-asm lowering ops
 * (unop/vop1/alt0).  Included by both the cproc front-end and the QBE
 * amd64 emitter so the integer encodings cannot drift. */
#ifndef X86ASM_H
#define X86ASM_H

enum {
	/* Ounop: result in an allocated register, optional input in arg1 */
	XU_BSR32 = 1,
	XU_BSR64,
	XU_BSF32,
	XU_BSF64,
	XU_TZCNT32,
	XU_TZCNT64,
	XU_POPCNT32,
	XU_POPCNT64,
	XU_RDFSBASE,
	XU_RDGSBASE,
	XU_READCR_BASE = 40,   /* + cr number (0,2,3,4,8) */
	XU_READDB_BASE = 60,   /* + db number (0..7) */
	XU_READSEG_BASE = 80,  /* + seg index */
	XU_READSEG_LAST = XU_READSEG_BASE + 5,

	/* Ovop1: void, optional input in arg1 */
	XV_PAUSE = 100,
	XV_MFENCE,
	XV_LFENCE,
	XV_SFENCE,
	XV_SWAPGS,
	XV_WBINVD,
	XV_NOP,
	XV_WRFSBASE,
	XV_WRGSBASE,
	XV_WRITECR_BASE = 120, /* + cr number */
	XV_WRITEDB_BASE = 140, /* + db number */
	XV_WRITESEG_BASE = 160,/* + seg index */
	XV_WRITESEG_LAST = XV_WRITESEG_BASE + 5,
	XV_LOADSEGFS = 170,
	XV_INVLPG,
	XV_CLFLUSH,
	XV_SGDT,
	XV_SIDT,
	XV_LGDT,
	XV_LIDT,
	XV_FXSAVEQ,
	XV_LDMXCSR,
	XV_SIMPLEMEM_LAST = XV_LDMXCSR,
	XV_FNINIT,
	XV_OUTB_IMM_BASE = 0x4000,
	XV_OUTB_IMM_LAST = 0x40ff,
};

/* Segment indices shared by selector encoding and emitter name table. */
enum {
	XSEG_DS = 0,
	XSEG_ES,
	XSEG_FS,
	XSEG_GS,
	XSEG_SS,
	XSEG_CS,
};

#endif
