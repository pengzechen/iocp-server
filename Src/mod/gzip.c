/*
 * gzip.c — HTTP gzip 压缩辅助模块实现
 *
 * 使用 zlib deflateInit2（windowBits=31 → gzip 格式）。
 */

#include "gzip.h"
#include <string.h>
#include <stdlib.h>
#include <zlib.h>


/* ------------------------------------------------------------------ */
int gzip_accepted(const char *accept_enc)
{
    if (!accept_enc) return 0;
    /* 简单字符串检索即可，不需要完整 q-value 解析 */
    return (strstr(accept_enc, "gzip") != NULL) ? 1 : 0;
}


/* ------------------------------------------------------------------ */
int gzip_compress(const void *src, size_t src_len,
                  char **out, size_t *out_len)
{
    if (!src || src_len < GZIP_MIN_SIZE || !out || !out_len)
        return -1;

    /* deflateInit2：windowBits = 15+16 → gzip 封装（非 zlib 格式） */
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION,
                     Z_DEFLATED,
                     15 + 16,   /* gzip */
                     8,         /* memLevel 8 */
                     Z_DEFAULT_STRATEGY) != Z_OK)
        return -1;

    /* 分配上界大小的缓冲区 */
    uLong bound = deflateBound(&zs, (uLong)src_len);
    char *buf = (char *)malloc(bound);
    if (!buf) { deflateEnd(&zs); return -1; }

    zs.next_in   = (Bytef *)src;
    zs.avail_in  = (uInt)src_len;
    zs.next_out  = (Bytef *)buf;
    zs.avail_out = (uInt)bound;

    int rc = deflate(&zs, Z_FINISH);
    deflateEnd(&zs);

    if (rc != Z_STREAM_END) { free(buf); return -1; }

    size_t compressed = (size_t)(bound - zs.avail_out);

    /* 压缩后更大（小文件常见），放弃压缩 */
    if (compressed >= src_len) { free(buf); return -1; }

    *out     = buf;
    *out_len = compressed;
    return 0;
}


/* ------------------------------------------------------------------ */
int gzip_mime_compressible(const char *mime)
{
    if (!mime) return 0;
    /* 文本 / JS / JSON / XML / SVG → 压缩 */
    if (strncmp(mime, "text/",        5) == 0) return 1;
    if (strncmp(mime, "application/javascript", 22) == 0) return 1;
    if (strncmp(mime, "application/json",       16) == 0) return 1;
    if (strncmp(mime, "application/xml",        15) == 0) return 1;
    if (strstr(mime, "svg"))                              return 1;
    /* 其余（图片、字体、已压缩格式）不压缩 */
    return 0;
}
