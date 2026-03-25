/*
 * views_upload.c - 文件上传功能
 *
 * 路由:
 *   GET  /upload  → view_upload_page  返回上传表单页面
 *   POST /upload  → view_upload_post  处理 multipart/form-data，保存文件
 *
 * 上传限制：由 main2.c 中 MAX_BODY_SIZE 控制（默认 16 MB）
 * 保存目录：./www/uploads/（不存在时自动创建）
 */

#include "views.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>    /* _mkdir, _wmkdir (Windows) */
#include <windows.h>   /* MultiByteToWideChar */

#define UPLOAD_DIR "./www/uploads"

/* ----------------------------------------------------------------
 * fopen_utf8 — Windows 下支持 UTF-8 路径的文件打开
 * ---------------------------------------------------------------- */
static FILE *fopen_utf8(const char *path_utf8, const char *mode)
{
    wchar_t wpath[1024];
    wchar_t wmode[16];
    MultiByteToWideChar(CP_UTF8, 0, path_utf8, -1, wpath, 1024);
    MultiByteToWideChar(CP_UTF8, 0, mode,      -1, wmode, 16);
    return _wfopen(wpath, wmode);
}

/* ----------------------------------------------------------------
 * 过滤文件名：只过滤 Windows 非法 ASCII 字符，保留 UTF-8 多字节序列
 * ---------------------------------------------------------------- */
static void sanitize_name(const char *src, char *dst, int n)
{
    /* Windows 文件名非法字符：/ \ : * ? " < > | 以及控制字符 */
    static const char *forbidden = "/\\:*?\"<>|";
    int j = 0;
    for (int i = 0; src[i] && j < n - 1; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c < 0x20) continue;               /* 控制字符 */
        if (c < 0x80 && strchr(forbidden, (char)c)) continue;  /* 非法 ASCII */
        dst[j++] = (char)c;
    }
    dst[j] = '\0';
    /* 防止空文件名或点开头（如 .htaccess） */
    if (j == 0) { strncpy(dst, "upload", n); dst[n - 1] = '\0'; }
    if (dst[0] == '.') dst[0] = '_';
}

/* ----------------------------------------------------------------
 * GET /upload — 返回上传表单页面（内部，由 view_upload 调用）
 * ---------------------------------------------------------------- */
static res_buf_t upload_page(const request_t *req)
{
    (void)req;
    static const char html[] =
        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        "<title>文件上传测试</title>"
        "<style>"
        "body{font-family:sans-serif;max-width:640px;margin:48px auto;color:#333}"
        "h2{margin-bottom:24px}"
        ".box{border:2px dashed #bbb;border-radius:8px;padding:24px}"
        "input[type=file]{display:block;margin:12px 0}"
        "button{padding:8px 24px;background:#4CAF50;color:#fff;border:none;"
        "       border-radius:4px;cursor:pointer;font-size:14px}"
        "button:hover{background:#43a047}"
        "#result{margin-top:20px;padding:12px;background:#f5f5f5;"
        "        border-radius:4px;display:none}"
        "#result.ok{border-left:4px solid #4CAF50}"
        "#result.err{border-left:4px solid #e53935}"
        "ul{margin:8px 0;padding-left:20px}"
        "</style></head><body>"
        "<h2>文件上传测试</h2>"
        "<div class=\"box\">"
        "  <p>支持多文件，最大 16 MB</p>"
        "  <input type=\"file\" id=\"fileInput\" multiple>"
        "  <button onclick=\"doUpload()\">上传</button>"
        "  <div id=\"result\"></div>"
        "</div>"
        "<script>"
        "function doUpload(){"
        "  var files=document.getElementById('fileInput').files;"
        "  if(!files.length){alert('请先选择文件');return;}"
        "  var fd=new FormData();"
        "  for(var i=0;i<files.length;i++) fd.append('file',files[i]);"
        "  var d=document.getElementById('result');"
        "  d.style.display='block';d.className='';d.textContent='上传中…';"
        "  fetch('/upload',{method:'POST',body:fd})"
        "    .then(function(r){"
        "      if(!r.ok) throw new Error('HTTP '+r.status+' '+r.statusText);"
        "      return r.json();"
        "    })"
        "    .then(function(data){"
        "      if(data.ok){"
        "        d.className='ok';"
        "        var s='<b>上传成功 '+data.files.length+' 个文件：</b><ul>';"
        "        data.files.forEach(function(f){"
        "          s+='<li>'+f.name+' <small>('+f.size+' bytes)</small></li>';});"
        "        d.innerHTML=s+'</ul>';"
        "      } else {"
        "        d.className='err';"
        "        d.textContent='上传失败: '+(data.msg||'未知错误');"
        "      }"
        "    })"
        "    .catch(function(e){"
        "      d.className='err';d.textContent='请求错误: '+e;"
        "    });"
        "}"
        "</script>"
        "</body></html>";

    return res_build_200(html);
}

/* ----------------------------------------------------------------
 * POST /upload — 接收 multipart/form-data，保存文件，返回 JSON
 * （内部，由 view_upload 调用）
 * ---------------------------------------------------------------- */
static res_buf_t upload_post(const request_t *req)
{
    /* 确保上传目录存在 */
    {
        wchar_t wdir[512];
        MultiByteToWideChar(CP_UTF8, 0, UPLOAD_DIR, -1, wdir, 512);
        _wmkdir(wdir);
    }

    if (req->multi_part_num < 0) {
        static const char *emsg = "{\"ok\":false,\"msg\":\"no multipart data\"}";
        response_t res;
        res_init(&res);
        res_set_head(&res, "HTTP/1.1 400 Bad Request");
        res_set_type(&res, "application/json; charset=utf-8");
        res_set_body(&res, (char *)emsg, (unsigned int)strlen(emsg));
        return res_build(&res);
    }

    /* 动态构建 JSON 响应缓冲区：每个文件预留 512 字节 */
    int   json_sz  = 256 + (req->multi_part_num + 1) * 512;
    char *json_buf = (char *)malloc((size_t)json_sz);
    if (!json_buf) {
        return res_build_200("{\"ok\":false,\"msg\":\"out of memory\"}");
    }

    int off   = snprintf(json_buf, json_sz, "{\"ok\":true,\"files\":[");
    int saved = 0;

    for (int i = 0; i <= req->multi_part_num; i++) {
        struct Multipart *mp = req->multi[i];
        if (!mp || !mp->data || mp->length <= 0) continue;
        if (mp->filename.data[0] == '\0') continue;  /* 跳过非文件字段 */

        /* 安全文件名（允许 UTF-8，过滤 Windows 非法字符） */
        char safe[512];
        sanitize_name(mp->filename.data, safe, sizeof(safe));

        /* 保存到磁盘 */
        char fpath[768];
        snprintf(fpath, sizeof(fpath), "%s/%s", UPLOAD_DIR, safe);

        FILE *fp = fopen_utf8(fpath, "wb");
        if (!fp) {
            off += snprintf(json_buf + off, json_sz - off,
                            "%s{\"name\":\"%s\",\"error\":\"fopen failed\"}",
                            saved > 0 ? "," : "", safe);
            saved++;
            continue;
        }
        fwrite(mp->data, 1, (size_t)mp->length, fp);
        fclose(fp);

        off += snprintf(json_buf + off, json_sz - off,
                        "%s{\"name\":\"%s\",\"size\":%d}",
                        saved > 0 ? "," : "", safe, mp->length);
        saved++;
    }

    /* 关闭 JSON 数组/对象 */
    if (off + 4 < json_sz) {
        json_buf[off++] = ']';
        json_buf[off++] = '}';
        json_buf[off]   = '\0';
    }

    response_t res;
    res_init(&res);
    res_set_head(&res, "HTTP/1.1 200 OK");
    res_set_type(&res, "application/json; charset=utf-8");
    res_set_body(&res, json_buf, (unsigned int)strlen(json_buf));
    res_buf_t out = res_build(&res);
    free(json_buf);
    return out;
}

/* ----------------------------------------------------------------
 * view_upload — 公开入口，注册到 /upload
 * GET  → 上传表单；POST → 保存文件返回 JSON
 * ---------------------------------------------------------------- */
res_buf_t view_upload(const request_t *req)
{
    if (strcmp(req->method, "POST") == 0)
        return upload_post(req);
    return upload_page(req);
}
