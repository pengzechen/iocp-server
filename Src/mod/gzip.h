/*
 * gzip.h — HTTP gzip 压缩辅助模块
 *
 * 封装 zlib deflate（gzip 格式）压缩，供 response / static_file 模块调用。
 */

#ifndef __GZIP_INCLUDE__
#define __GZIP_INCLUDE__

#include <stddef.h>

/* 压缩结果不小于原始大小时跳过压缩的阈值（字节） */
#define GZIP_MIN_SIZE 1024

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 判断 Accept-Encoding 头值中是否包含 gzip。
 * accept_enc 可为 NULL（视为不支持）。
 * 返回 1 = 支持 gzip，0 = 不支持。
 */
int gzip_accepted(const char *accept_enc);

/*
 * 将 src[src_len] 以 gzip 格式压缩。
 * 成功时 *out 指向 malloc 的压缩缓冲区（调用者负责 free），*out_len 为压缩后字节数。
 * 返回  0 = 成功
 *       -1 = 压缩失败或压缩结果不小于原始数据（调用者应直接使用原始数据）
 */
int gzip_compress(const void *src, size_t src_len,
                  char **out, size_t *out_len);

/*
 * 判断 MIME 类型是否值得压缩（文本类型返回 1，图片/字体/已压缩格式返回 0）。
 */
int gzip_mime_compressible(const char *mime);

#ifdef __cplusplus
}
#endif

#endif /* __GZIP_INCLUDE__ */
