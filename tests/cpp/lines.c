/* #line, linemarkers, spliced lines and multi-line macro arguments
 * (wave-3 C-3). */
#define F(x) x
#define L __LINE__

int a = F(
__LINE__
);
int b = __LINE__;
int c = __LINE__ \
, d = __LINE__;
int e = L
+ L;
#line 100
int f = __LINE__;
#line 200 "renamed.c"
int g = __LINE__;
const char *h = __FILE__;
# 300 "mark.c"
int i = __LINE__;
const char *j = __FILE__;
int k = __LINE__;
