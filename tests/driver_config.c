/* Check the host driver's generated config.h macro baseline. */
#if !defined(__x86_64__) || !defined(__LP64__)
#error missing x86_64 LP64 predefined macro
#endif
#if __GNUC__ != 5
#error unexpected __GNUC__ baseline
#endif
#if __SIZEOF_LONG__ != 8 || __SIZEOF_POINTER__ != 8
#error unexpected word size
#endif
#if __STDC_VERSION__ != 201112L
#error unexpected C standard baseline
#endif
#if __STDC_NO_ATOMICS__ != 1 || __STDC_NO_COMPLEX__ != 1
#error optional features should be advertised as absent
#endif

int
main(void)
{
	long x = 0x1122334455667788L;

	return (int)(x & 0xff) == 0x88 ? 0 : 1;
}
