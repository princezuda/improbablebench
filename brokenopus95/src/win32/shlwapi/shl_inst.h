/* Instantiates shl_t.h for char and WCHAR. */
#define TCH char
#define F(n) n##A
#define TS(x) x
#define WIDE 0
#include "shl_t.h"
#undef TCH
#undef F
#undef TS
#undef WIDE

#define TCH WCHAR
#define F(n) n##W
#define TS(x) L##x
#define WIDE 1
#include "shl_t.h"
#undef TCH
#undef F
#undef TS
#undef WIDE
