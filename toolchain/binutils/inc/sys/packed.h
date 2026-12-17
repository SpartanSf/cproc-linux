#ifndef _SYS_PACKED_H
#define _SYS_PACKED_H

/*
 * Portable spelling for on-disk "packed" structures.
 *
 * The GNU attribute has two accepted placements and the two compilers
 * that build Cproc-Linux in-guest disagree about which:
 *
 *   GCC / clang / cproc:  struct __attribute__((packed)) s { ... };
 *   pcc (usr/toolchain):  struct s { ... } __attribute__((packed));
 *
 * (cproc's decl.c only allows ATTRPACKED in the declaration specifier,
 * right after `struct`/`union`; pcc's parser only consumes it after the
 * closing brace.)  Declare a packed aggregate as
 *
 *   struct  ZE_PACKED_BEGIN  s  { ... }  ZE_PACKED_END;
 *   typedef struct ZE_PACKED_BEGIN { ... } ZE_PACKED_END Name;
 *
 * The default is the GCC/cproc tag-position form; the pcc path defines
 * ZE_PACKED_AT_END (the in-guest `cc` shim adds it when
 * CPROC_CC_IMPL=pcc) to move the attribute after the brace instead.
 */
#if defined(ZE_PACKED_AT_END)
#define ZE_PACKED_BEGIN
#define ZE_PACKED_END   __attribute__((packed))
#else
#define ZE_PACKED_BEGIN __attribute__((packed))
#define ZE_PACKED_END
#endif

#endif /* _SYS_PACKED_H */
