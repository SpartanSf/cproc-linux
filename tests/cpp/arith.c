/* #if character escapes and usual arithmetic conversions (wave-3 C-1). */
#if '\n' == 10 && '\101' == 'A' && '\x41' == 65 && '\377' == -1 && '\xff' == -1
arith_escapes
#else
arith_escapes_bad
#endif

#if 'ab' == (('a' << 8) | 'b')
arith_multichar
#else
arith_multichar_bad
#endif

#if -1 < 1U
arith_unsigned_bad
#else
arith_unsigned
#endif

#if 0xffffffffffffffffULL == -1ULL
arith_ull
#else
arith_ull_bad
#endif

#if 0xffffffff > 0
arith_hex
#else
arith_hex_bad
#endif

#if -1 > 0U
arith_conv
#else
arith_conv_bad
#endif

#if (-7) / 2 == -3 && (-7) % 2 == -1
arith_sdiv
#else
arith_sdiv_bad
#endif

#if (18446744073709551615ULL / 2) == 9223372036854775807
arith_udiv
#else
arith_udiv_bad
#endif

#if 'a' == 97 && L'a' == 97 && u'a' == 97 && U'a' == 97
arith_charlits
#else
arith_charlits_bad
#endif
