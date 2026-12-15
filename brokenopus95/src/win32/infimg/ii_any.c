/* INFIMG: format sniffing. */
#include "ii.h"

int ii_decode_any(const ii_u8 *d, size_t n, ii_image *out)
{
    out->px = 0;
    out->w = out->h = 0;
    if (n >= 8 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G')
        return ii_decode_png(d, n, out);
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8)
        return ii_decode_jpeg(d, n, out);
    if (n >= 12 && !ii_memcmp_local(d, "RIFF", 4) && !ii_memcmp_local(d + 8, "WEBP", 4))
        return ii_decode_webp(d, n, out);
    if (n >= 2 && d[0] == 'B' && d[1] == 'M')
        return ii_decode_bmp(d, n, out);
    if (n >= 6 && !ii_memcmp_local(d, "GIF8", 4))
        return ii_decode_gif(d, n, out);
    return II_EFORMAT;
}
