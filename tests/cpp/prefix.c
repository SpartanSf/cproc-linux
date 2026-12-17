/* defined / __has_include need a left identifier boundary (C-5). */
#define pre_defined 1
#if pre_defined
prefix_defined_ok
#else
prefix_defined_bad
#endif

#define my__has_include 1
#if my__has_include
prefix_has_include_ok
#else
prefix_has_include_bad
#endif
