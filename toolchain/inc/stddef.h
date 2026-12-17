#ifndef _STDDEF_H
#define _STDDEF_H

#if defined(__x86_64__) || defined(__LP64__)
typedef unsigned long size_t;
typedef long          ptrdiff_t;
#else
typedef unsigned int  size_t;
typedef int           ptrdiff_t;
#endif

#ifndef NULL
#define NULL ((void *)0)
#endif

#ifndef offsetof
#define offsetof(type, member) ((size_t)&(((type *)0)->member))
#endif

#endif /* _STDDEF_H */
