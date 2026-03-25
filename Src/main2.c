#include <WinSock2.h>
#include <Ws2tcpip.h>   /* sockaddr_in6 / in6addr_any */
#include <MSWSock.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mod/log.h"
#include "mod/request.h"
#include "mod/response.h"
#include "mod/router.h"
#include "mod/ws.h"
#include "mod/static_file.h"
#include "mod/middleware.h"
#include "mod/lua_engine.h"
#include "views/views.h"

/* MinGW 9.2 的 ws2tcpip.h 缺少此宏，Windows SDK 固定值为 27 */
#ifndef IPV6_V6ONLY
#define IPV6_V6ONLY 27
#endif

#pragma comment(lib, "ws2_32.lib")

#define PORT         8080
#define DATA_BUFSIZE 8192
#define OP_READ      1
#define OP_WRITE     2      /* WSASend overlapped 异步写 */

/* 写完成后由 PER_HANDLE_DATA.after_write 指定后续动作 */
#define AFTER_WRITE_READ  1      /* 写完后投递下一次 WSARecv */
#define AFTER_WRITE_CLOSE 2      /* 写完后关闭连接 */
#define AFTER_WRITE_CONTINUE 3   /* 继续发送下一块数据（多块/文件流） */
#define AFTER_WRITE_DRAIN_CLOSE 4 /* 丢弃剩余入站数据再关闭（用于 413 等） */

#define OP_BODY_READ     3       /* 大 body 接收中（headers 已完整，等待 body） */
#define OP_DRAIN         4       /* 413/431 已发送，正在丢弃过大 body 直到 peer 关闭 */
#define MAX_BODY_SIZE    (16 * 1024 * 1024)  /* POST body 最大 16 MB */

/* 前向声明，允许 PER_HANDLE_DATA 提前引用 IO_NODE 指针 */
struct s_IO_NODE;
typedef struct s_IO_NODE IO_NODE;

/* 重置 PerIoData 准备下一次 WSARecv：只清 OVERLAPPED 头部（40字节），
 * 不清 Buffer（8192字节），因为 WSARecv 会完整覆盖它。 */
#define RESET_IO_FOR_RECV(p) \
    do { \
        ZeroMemory(&(p)->Overlapped, sizeof(OVERLAPPED)); \
        (p)->DataBuf.buf = (p)->Buffer; \
        (p)->DataBuf.len = DATA_BUFSIZE; \
        (p)->Operation   = OP_READ; \
    } while(0)




typedef struct
{
    OVERLAPPED Overlapped;
    WSABUF     DataBuf;
    CHAR       Buffer[DATA_BUFSIZE];
    DWORD      Operation;
} PER_IO_OPERATION_DATA, *LPPER_IO_OPERATION_DATA;


typedef struct
{
    SOCKET        Socket;
    int           after_write;     /* AFTER_WRITE_READ / AFTER_WRITE_CLOSE / AFTER_WRITE_CONTINUE */
    IO_NODE      *read_ion;        /* 读 IO 节点 */
    IO_NODE      *write_ion;       /* 写 IO 节点（WSASend 用） */
    int           is_websocket;    /* 0=HTTP, 1=WebSocket */
    ws_handler_fn ws_handler;      /* WebSocket 消息回调 */
    /* 多块发送状态（静态文件 / 大响应） */
    char         *send_buf;        /* 待发缓冲区（malloc），NULL = 未使用 */
    int           send_total;      /* send_buf 总字节数 */
    int           send_offset;     /* 已发字节数 */
    HANDLE        hFile;           /* 大文件句柄，INVALID_HANDLE_VALUE = 未使用 */
    DWORD         file_remaining;  /* 文件剩余字节数 */
    DWORD         recv_total;      /* HTTP 请求已累积接收字节数（分包时使用） */
    /* 大 body 接收状态（Content-Length > DATA_BUFSIZE 时使用） */
    char         *full_buf;        /* headers+body 合并缓冲区（malloc），NULL=未使用 */
    int           full_total;      /* full_buf 应填总字节数 */
    int           full_received;   /* 已写入 full_buf 的字节数 */
} PER_HANDLE_DATA, *LPPER_HANDLE_DATA;


/* ================================================================
 * 对象池（自旋临界区 + 侵入式单链表，O(1) 分配/归还）
 * ================================================================ */
#define POOL_SIZE 4096

/* 侵入式链表节点（必须是 wrapper 结构体的第一个成员） */
typedef struct _POOL_NODE { struct _POOL_NODE *next; } POOL_NODE;

typedef struct { POOL_NODE link; PER_HANDLE_DATA      data; } HANDLE_NODE;
struct s_IO_NODE { POOL_NODE link; PER_IO_OPERATION_DATA data; };

static CRITICAL_SECTION g_handle_cs;
static HANDLE_NODE     *g_handle_head;
static CRITICAL_SECTION g_io_cs;
static IO_NODE         *g_io_head;

static void pool_init(void)
{
    InitializeCriticalSectionAndSpinCount(&g_handle_cs, 400);
    InitializeCriticalSectionAndSpinCount(&g_io_cs,     400);
    for (int i = 0; i < POOL_SIZE; i++) {
        HANDLE_NODE *hn  = (HANDLE_NODE *)malloc(sizeof(HANDLE_NODE));
        if (hn)  { hn->link.next  = (POOL_NODE *)g_handle_head; g_handle_head = hn; }
        IO_NODE   *ion = (IO_NODE   *)malloc(sizeof(IO_NODE));
        if (ion) { ion->link.next = (POOL_NODE *)g_io_head;     g_io_head    = ion; }
    }
    printf("Pool initialized: %d HANDLE + %d IO nodes (%.1f KB)\n",
           POOL_SIZE, POOL_SIZE,
           (double)(POOL_SIZE * (sizeof(HANDLE_NODE) + sizeof(IO_NODE))) / 1024.0);
}

static LPPER_HANDLE_DATA handle_alloc(void)
{
    EnterCriticalSection(&g_handle_cs);
    HANDLE_NODE *n = g_handle_head;
    if (n) g_handle_head = (HANDLE_NODE *)n->link.next;
    LeaveCriticalSection(&g_handle_cs);

    if (!n) {
        n = (HANDLE_NODE *)malloc(sizeof(HANDLE_NODE));
        if (!n) return NULL;
    }
    ZeroMemory(&n->data, sizeof(PER_HANDLE_DATA));
    n->data.hFile = INVALID_HANDLE_VALUE;
    return &n->data;
}

static void handle_free(LPPER_HANDLE_DATA p)
{
    HANDLE_NODE *n = CONTAINING_RECORD(p, HANDLE_NODE, data);
    EnterCriticalSection(&g_handle_cs);
    n->link.next = (POOL_NODE *)g_handle_head;
    g_handle_head = n;
    LeaveCriticalSection(&g_handle_cs);
}

static IO_NODE *io_alloc(void)
{
    EnterCriticalSection(&g_io_cs);
    IO_NODE *n = g_io_head;
    if (n) g_io_head = (IO_NODE *)n->link.next;
    LeaveCriticalSection(&g_io_cs);

    if (!n) {
        n = (IO_NODE *)malloc(sizeof(IO_NODE));
        if (!n) return NULL;
    }
    ZeroMemory(&n->data, sizeof(PER_IO_OPERATION_DATA));
    return n;
}

static void io_free(IO_NODE *n)
{
    EnterCriticalSection(&g_io_cs);
    n->link.next = (POOL_NODE *)g_io_head;
    g_io_head = n;
    LeaveCriticalSection(&g_io_cs);
}


/* ================================================================
 * 生命周期控制（优雅关机）
 *
 * 停止策略：
 *   第 1 次 Ctrl+C ── 优雅关机：停止 accept，等待已有连接（含 WebSocket
 *                      长连接）自然结束，最长等待 DRAIN_TIMEOUT_MS 毫秒。
 *   第 2 次 Ctrl+C ── 立即 ExitProcess(0)。
 *
 * 后台运行方式（Windows）：
 *   PowerShell: Start-Process -NoNewWindow .\bin\server2.exe
 *   CMD       : start /b bin\server2.exe
 *   服务化    : 使用 NSSM（nssm.cc）封装为 Windows Service
 * ================================================================ */
#define DRAIN_TIMEOUT_MS 30000   /* 优雅关机最长等待时间（毫秒） */

static volatile LONG g_shutdown    = 0;   /* 0=运行  1=优雅关机中  2=强制 */
static volatile LONG g_active_conn = 0;   /* 当前活跃连接数 */
static HANDLE        g_hCompPort   = NULL;
static SOCKET        g_sListen     = INVALID_SOCKET;
static int           g_nWorkers    = 0;

/*
 * Ctrl+C / 窗口关闭 / 系统关机 → 均由此回调响应。
 * 回调运行在独立线程，只做原子操作 + closesocket 是安全的。
 */
static BOOL WINAPI console_ctrl_handler(DWORD type)
{
    /* ---- Ctrl+Break → 热重载 Lua 脚本（不影响当前活跃连接） ---- */
    if (type == CTRL_BREAK_EVENT) {
        printf("\r\n[server] Ctrl+Break: reloading Lua scripts...\r\n");
        fflush(stdout);
        lua_engine_reload();
        return TRUE;
    }

    if (type == CTRL_C_EVENT      ||
        type == CTRL_CLOSE_EVENT  ||
        type == CTRL_SHUTDOWN_EVENT)
    {
        LONG prev = InterlockedCompareExchange(&g_shutdown, 1, 0);
        if (prev == 0) {
            fprintf(stdout,
                    "\r\n[server] 优雅关机：已停止接受新连接，等待活跃连接结束..."
                    "\r\n         再次按 Ctrl+C 可立即强制退出。\r\n");
            fflush(stdout);
            closesocket(g_sListen);   /* 使阻塞中的 accept() 立即返回错误 */
        } else {
            fprintf(stdout, "\r\n[server] 强制退出！\r\n");
            fflush(stdout);
            ExitProcess(0);
        }
        return TRUE;
    }
    return FALSE;
}

/*
 * stdin 命令线程：在控制台窗口中输入命令并回车执行。
 *
 *   reload  ── 热重载 Lua 脚本（不影响活跃连接）
 *   status  ── 打印当前活跃连接数
 *   quit    ── 优雅关机（等同第 1 次 Ctrl+C）
 *   help    ── 打印命令列表
 *
 * 线程在 main() 返回时随进程一起退出，无需显式回收。
 */
static DWORD WINAPI stdin_cmd_thread(LPVOID lpParam)
{
    (void)lpParam;
    char line[256];
    while (fgets(line, sizeof(line), stdin)) {
        /* 去掉末尾换行/回车 */
        int len = (int)strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r'))
            line[--len] = '\0';

        if (_stricmp(line, "reload") == 0) {
            printf("[server] Reloading Lua scripts...\n");
            fflush(stdout);
            lua_engine_reload();
        } else if (_stricmp(line, "status") == 0) {
            printf("[server] Active connections: %ld\n", (long)g_active_conn);
            fflush(stdout);
        } else if (_stricmp(line, "quit")  == 0 ||
                   _stricmp(line, "exit")  == 0 ||
                   _stricmp(line, "stop")  == 0) {
            LONG prev = InterlockedCompareExchange(&g_shutdown, 1, 0);
            if (prev == 0) {
                printf("[server] 优雅关机：已停止接受新连接，等待活跃连接结束...\n");
                fflush(stdout);
                closesocket(g_sListen);
            } else {
                printf("[server] 强制退出！\n");
                fflush(stdout);
                ExitProcess(0);
            }
            break;   /* 关机后退出命令循环 */
        } else if (len > 0) {
            /* 未知命令，打印帮助 */
            printf("[server] 可用命令: reload | status | quit\n");
            fflush(stdout);
        }
    }
    return 0;
}

/* forward declaration */
static void close_client(LPPER_HANDLE_DATA phd);

/*
 * 将写缓冲区数据通过 WSASend（overlapped）异步发出。
 * 写完成后 IOCP 通知，再根据 after_write 决定后续：
 *   AFTER_WRITE_READ  → 投递下一次 WSARecv
 *   AFTER_WRITE_CLOSE → 关闭连接
 * 若 buffer 无数据，直接执行后续动作。
 */
static void start_async_write(LPPER_HANDLE_DATA phd, int after_write,
                               const char *data, int len)
{
    PER_IO_OPERATION_DATA *wio = &phd->write_ion->data;

    if (len <= 0) {
        if (after_write == AFTER_WRITE_READ) {
            PER_IO_OPERATION_DATA *rio = &phd->read_ion->data;
            RESET_IO_FOR_RECV(rio);
            DWORD Flags = 0, dwRecv = 0;
            WSARecv(phd->Socket, &rio->DataBuf, 1,
                    &dwRecv, &Flags, &rio->Overlapped, NULL);
        } else {
            close_client(phd);
        }
        return;
    }

    /* 数据拷贝到写节点的 Buffer（最大 DATA_BUFSIZE）*/
    int copy_len = len < DATA_BUFSIZE ? len : DATA_BUFSIZE;
    memcpy(wio->Buffer, data, copy_len);

    ZeroMemory(&wio->Overlapped, sizeof(OVERLAPPED));
    wio->DataBuf.buf = wio->Buffer;
    wio->DataBuf.len = (ULONG)copy_len;
    wio->Operation   = OP_WRITE;
    phd->after_write = after_write;

    DWORD dwSent = 0;
    WSASend(phd->Socket, &wio->DataBuf, 1, &dwSent, 0, &wio->Overlapped, NULL);
}


/*
 * 多块发送：支持任意大小的数据缓冲区，以及可选的文件体。
 *
 * 小文件：buf = HTTP头+文件体（完整响应），hFile = INVALID_HANDLE_VALUE
 * 大文件：buf = HTTP头，hFile = 打开的文件句柄，file_remaining = 文件大小
 *
 * 取得 buf 的所有权，发送完毕后自动 free。
 * hFile 发送完毕后自动 CloseHandle。
 */
static void start_chunked_send(LPPER_HANDLE_DATA phd,
                                char *buf, int total,
                                HANDLE hFile, DWORD file_remaining)
{
    phd->send_buf       = buf;
    phd->send_total     = total;
    phd->send_offset    = 0;
    phd->hFile          = hFile;
    phd->file_remaining = file_remaining;

    /* 发送第一块 */
    PER_IO_OPERATION_DATA *wio = &phd->write_ion->data;
    int chunk = (total < DATA_BUFSIZE) ? total : DATA_BUFSIZE;
    memcpy(wio->Buffer, buf, chunk);
    phd->send_offset = chunk;

    ZeroMemory(&wio->Overlapped, sizeof(OVERLAPPED));
    wio->DataBuf.buf = wio->Buffer;
    wio->DataBuf.len = (ULONG)chunk;
    wio->Operation   = OP_WRITE;
    phd->after_write = AFTER_WRITE_CONTINUE;

    DWORD dwSent = 0;
    WSASend(phd->Socket, &wio->DataBuf, 1, &dwSent, 0, &wio->Overlapped, NULL);
}

static void close_client(LPPER_HANDLE_DATA phd)
{
    /* 清理大 body 接收缓冲区 */
    if (phd->full_buf)  { free(phd->full_buf);  phd->full_buf  = NULL; }
    /* 清理多块发送 / 文件流资源 */
    if (phd->send_buf)  { free(phd->send_buf);  phd->send_buf  = NULL; }
    if (phd->hFile != INVALID_HANDLE_VALUE) {
        CloseHandle(phd->hFile);
        phd->hFile = INVALID_HANDLE_VALUE;
    }

    shutdown(phd->Socket, SD_SEND);
    closesocket(phd->Socket);
    if (phd->read_ion)  io_free(phd->read_ion);
    if (phd->write_ion) io_free(phd->write_ion);
    handle_free(phd);
    InterlockedDecrement(&g_active_conn);   /* 连接关闭，计数递减 */
}


/* ================================================================
 * get_content_length — 从原始 HTTP 头文本中提取 Content-Length 值
 * 大小写不敏感（Windows _strnicmp）
 * ================================================================ */
static long get_content_length(const char *buf)
{
    const char *p = buf;
    while (*p) {
        if (_strnicmp(p, "content-length:", 15) == 0) {
            p += 15;
            while (*p == ' ' || *p == '\t') p++;
            return atol(p);
        }
        /* 跳到下一行 */
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return 0;
}


/* ================================================================
 * dispatch_http — HTTP 请求完整后的路由分发
 *
 * http_data 指向包含完整请求（headers + body）的缓冲区，
 * 可以是 PerIoData->Buffer（小请求）或 full_buf（大 body）。
 * 函数不负责释放 http_data，由调用方处理。
 * ================================================================ */
static void dispatch_http(LPPER_HANDLE_DATA PerHandleData, char *http_data)
{
    request_t req;
    req_parse_init(&req);
    req_parse_http(&req, http_data);

    log_info(__FILE__, __LINE__, "%s %s", req.method, req.path);

    /* ==== WebSocket 升级检测 ==== */
    if (ws_is_upgrade(&req)) {
        ws_handler_fn handler = ws_route_find(req.path);
        if (handler) {
            char ws_key[128] = {0};
            req_get_ws_key(&req, ws_key);
            res_buf_t accept = ws_build_accept(ws_key);

            PerHandleData->is_websocket = 1;
            PerHandleData->ws_handler   = handler;

            start_async_write(PerHandleData, AFTER_WRITE_READ,
                              accept.data, (int)accept.size);
            free(accept.data);
            req_free(&req);
            return;
        }
    }

    /* ==== C before 中间件 ==== */
    {
        res_buf_t mw_out = {0};
        if (mw_run_before(&req, &mw_out)) {
            start_async_write(PerHandleData, AFTER_WRITE_CLOSE,
                              mw_out.data, (int)mw_out.size);
            free(mw_out.data);
            req_free(&req);
            return;
        }
    }

    /* ==== Lua before 中间件 ==== */
    {
        res_buf_t mw_out = {0};
        if (lua_mw_run_before(&req, &mw_out)) {
            start_async_write(PerHandleData, AFTER_WRITE_CLOSE,
                              mw_out.data, (int)mw_out.size);
            free(mw_out.data);
            req_free(&req);
            return;
        }
    }

    /* ==== C 路由分发（优先匹配） ==== */
    view_fn fn = router_find(req.path);
    if (fn) {
        res_buf_t buf = fn(&req);
        mw_run_after(&req, &buf);
        lua_mw_run_after(&req, &buf);
        start_async_write(PerHandleData, AFTER_WRITE_CLOSE,
                          buf.data, (int)buf.size);
        free(buf.data);
        req_free(&req);
        return;
    }

    /* ==== Lua 路由分发 ==== */
    {
        res_buf_t buf = lua_route_dispatch(&req);
        if (buf.data) {
            mw_run_after(&req, &buf);
            lua_mw_run_after(&req, &buf);
            start_async_write(PerHandleData, AFTER_WRITE_CLOSE,
                              buf.data, (int)buf.size);
            free(buf.data);
            req_free(&req);
            return;
        }
    }

    /* ==== 静态文件服务 ==== */
    sf_result_t fr = sf_serve(req.path);
    if (fr.found) {
        if (fr.is_large) {
            start_chunked_send(PerHandleData,
                               fr.header, fr.header_len,
                               fr.hFile, fr.file_size);
        } else {
            int total = fr.header_len + fr.body_len;
            char *combined = (char *)malloc(total);
            if (combined) {
                memcpy(combined, fr.header, fr.header_len);
                memcpy(combined + fr.header_len, fr.body, fr.body_len);
                start_chunked_send(PerHandleData, combined, total,
                                   INVALID_HANDLE_VALUE, 0);
            }
            free(fr.header);
            free(fr.body);
        }
        req_free(&req);
        return;
    }

    /* ==== 404 ==== */
    {
        res_buf_t buf = res_build_404();
        start_async_write(PerHandleData, AFTER_WRITE_CLOSE,
                          buf.data, (int)buf.size);
        free(buf.data);
    }
    req_free(&req);
}


SOCKET BindServerOverlapped(int nPort)
{
    SOCKET sServer = WSASocket(AF_INET6, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED);

    /* SO_REUSEADDR：服务端快速重启时立即绑定端口 */
    int reuse = 1;
    setsockopt(sServer, SOL_SOCKET, SO_REUSEADDR,
               (const char *)&reuse, sizeof(reuse));

    struct sockaddr_in6 servAddr6;
    ZeroMemory(&servAddr6, sizeof(servAddr6));
    servAddr6.sin6_family = AF_INET6;
    servAddr6.sin6_port   = htons(nPort);
    servAddr6.sin6_addr   = in6addr_any;

    int v6only = 0;
    setsockopt(sServer, IPPROTO_IPV6, IPV6_V6ONLY,
               (const char *)&v6only, sizeof(v6only));

    bind(sServer, (struct sockaddr *)&servAddr6, sizeof(servAddr6));
    listen(sServer, SOMAXCONN);
    return sServer;
}


DWORD WINAPI ProcessIO(LPVOID lpParam)
{
    HANDLE                  CompletionPort = (HANDLE)lpParam;
    DWORD                   BytesTransferred;
    LPPER_HANDLE_DATA       PerHandleData;
    LPPER_IO_OPERATION_DATA PerIoData;

    while (1) {
        BOOL ok = GetQueuedCompletionStatus(
            CompletionPort,
            &BytesTransferred,
            (PULONG_PTR)&PerHandleData,
            (LPOVERLAPPED *)&PerIoData,
            INFINITE);

        /* 主线程通过 PostQueuedCompletionStatus(port,0,NULL,NULL) 发来的退出信号 */
        if (ok && PerHandleData == NULL) {
            /* 链式传递给下一个工作线程，然后本线程退出 */
            PostQueuedCompletionStatus(g_hCompPort, 0, 0, NULL);
            return 0;
        }

        if (!ok || BytesTransferred == 0) {
            if (PerHandleData) close_client(PerHandleData);
            continue;
        }

        /* --- 写操作完成（OP_WRITE）--- */
        if (PerIoData->Operation == OP_WRITE) {
            if (PerHandleData->after_write == AFTER_WRITE_READ) {
                PER_IO_OPERATION_DATA *rio = &PerHandleData->read_ion->data;
                RESET_IO_FOR_RECV(rio);
                DWORD Flags = 0, dwRecv = 0;
                WSARecv(PerHandleData->Socket, &rio->DataBuf, 1,
                        &dwRecv, &Flags, &rio->Overlapped, NULL);
            } else if (PerHandleData->after_write == AFTER_WRITE_CONTINUE) {
                /* ---- 多块发送/文件流 ---- */
                PER_IO_OPERATION_DATA *wio = &PerHandleData->write_ion->data;

                /* 阶段1：send_buf 中还有剩余数据 */
                if (PerHandleData->send_offset < PerHandleData->send_total) {
                    int remain = PerHandleData->send_total - PerHandleData->send_offset;
                    int chunk  = (remain < DATA_BUFSIZE) ? remain : DATA_BUFSIZE;
                    memcpy(wio->Buffer,
                           PerHandleData->send_buf + PerHandleData->send_offset,
                           chunk);
                    PerHandleData->send_offset += chunk;

                    ZeroMemory(&wio->Overlapped, sizeof(OVERLAPPED));
                    wio->DataBuf.buf = wio->Buffer;
                    wio->DataBuf.len = (ULONG)chunk;
                    wio->Operation   = OP_WRITE;
                    /* after_write 保持 AFTER_WRITE_CONTINUE */
                    DWORD dwSent = 0;
                    WSASend(PerHandleData->Socket, &wio->DataBuf, 1,
                            &dwSent, 0, &wio->Overlapped, NULL);
                }
                /* 阶段2：从文件读取下一块 */
                else if (PerHandleData->hFile != INVALID_HANDLE_VALUE
                         && PerHandleData->file_remaining > 0) {
                    DWORD to_read = (PerHandleData->file_remaining < DATA_BUFSIZE)
                                    ? PerHandleData->file_remaining
                                    : DATA_BUFSIZE;
                    DWORD bytesRead = 0;
                    ReadFile(PerHandleData->hFile, wio->Buffer,
                             to_read, &bytesRead, NULL);

                    if (bytesRead > 0) {
                        PerHandleData->file_remaining -= bytesRead;

                        ZeroMemory(&wio->Overlapped, sizeof(OVERLAPPED));
                        wio->DataBuf.buf = wio->Buffer;
                        wio->DataBuf.len = (ULONG)bytesRead;
                        wio->Operation   = OP_WRITE;
                        DWORD dwSent = 0;
                        WSASend(PerHandleData->Socket, &wio->DataBuf, 1,
                                &dwSent, 0, &wio->Overlapped, NULL);
                    } else {
                        /* 读取失败，关闭 */
                        close_client(PerHandleData);
                    }
                }
                /* 阶段3：全部发送完毕 */
                else {
                    if (PerHandleData->send_buf) {
                        free(PerHandleData->send_buf);
                        PerHandleData->send_buf = NULL;
                    }
                    if (PerHandleData->hFile != INVALID_HANDLE_VALUE) {
                        CloseHandle(PerHandleData->hFile);
                        PerHandleData->hFile = INVALID_HANDLE_VALUE;
                    }
                    close_client(PerHandleData);
                }
            } else if (PerHandleData->after_write == AFTER_WRITE_DRAIN_CLOSE) {
                /* 413 已发送，关闭发送方向，然后投递 WSARecv 丢弃剩余 body */
                shutdown(PerHandleData->Socket, SD_SEND);
                PER_IO_OPERATION_DATA *rio = &PerHandleData->read_ion->data;
                ZeroMemory(&rio->Overlapped, sizeof(OVERLAPPED));
                rio->DataBuf.buf = rio->Buffer;
                rio->DataBuf.len = DATA_BUFSIZE;
                rio->Operation   = OP_DRAIN;
                DWORD FlagsDr = 0, dwRecvDr = 0;
                WSARecv(PerHandleData->Socket, &rio->DataBuf, 1,
                        &dwRecvDr, &FlagsDr, &rio->Overlapped, NULL);
            } else {
                close_client(PerHandleData);
            }
            continue;
        }

        /* --- 丢弃模式：将入站数据读光后关闭（OP_DRAIN）--- */
        if (PerIoData->Operation == OP_DRAIN) {
            /* BytesTransferred==0 表示 peer 已关闭，安全关闭 */
            if (BytesTransferred == 0) {
                close_client(PerHandleData);
            } else {
                /* 还有数据，继续丢弃 */
                ZeroMemory(&PerIoData->Overlapped, sizeof(OVERLAPPED));
                PerIoData->DataBuf.buf = PerIoData->Buffer;
                PerIoData->DataBuf.len = DATA_BUFSIZE;
                PerIoData->Operation   = OP_DRAIN;
                DWORD FlagsDr2 = 0, dwRecvDr2 = 0;
                WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                        &dwRecvDr2, &FlagsDr2, &PerIoData->Overlapped, NULL);
            }
            continue;
        }

        /* --- 大 body 接收中（OP_BODY_READ）--- */
        if (PerIoData->Operation == OP_BODY_READ) {
            PerHandleData->full_received += (int)BytesTransferred;
            if (PerHandleData->full_received < PerHandleData->full_total) {
                /* body 还未全部到齐，继续读：每次最多投递 DATA_BUFSIZE 避免锁大块非分页池 */
                PER_IO_OPERATION_DATA *rio = &PerHandleData->read_ion->data;
                ZeroMemory(&rio->Overlapped, sizeof(OVERLAPPED));
                int remaining = PerHandleData->full_total - PerHandleData->full_received;
                int chunk     = (remaining < DATA_BUFSIZE) ? remaining : DATA_BUFSIZE;
                rio->DataBuf.buf = PerHandleData->full_buf + PerHandleData->full_received;
                rio->DataBuf.len = (DWORD)chunk;
                rio->Operation   = OP_BODY_READ;
                DWORD FlagsB = 0, dwRecvB = 0;
                WSARecv(PerHandleData->Socket, &rio->DataBuf, 1,
                        &dwRecvB, &FlagsB, &rio->Overlapped, NULL);
            } else {
                /* 全部 body 到齐，分发 */
                char *full = PerHandleData->full_buf;
                full[PerHandleData->full_total] = '\0';
                PerHandleData->full_buf      = NULL;
                PerHandleData->full_total    = 0;
                PerHandleData->full_received = 0;
                dispatch_http(PerHandleData, full);
                free(full);
            }
            continue;
        }

        /* --- 读操作完成（OP_READ）--- */
        /* 计算本次累积总字节（支持分包追加读） */
        DWORD total_recv = PerHandleData->recv_total + BytesTransferred;
        PerIoData->Buffer[total_recv] = '\0';  /* 全部数据后放 null 终止符 */

        /* ==== WebSocket 连接：帧解析路径 ==== */
        if (PerHandleData->is_websocket) {
            ws_frame_t frame;
            int rc = ws_parse_frame((unsigned char *)PerIoData->Buffer,
                                    BytesTransferred, &frame);
            if (rc != 0) {
                close_client(PerHandleData);
                continue;
            }

            if (frame.opcode == WS_OP_CLOSE) {
                ws_buf_t cf = ws_build_close();
                start_async_write(PerHandleData, AFTER_WRITE_CLOSE,
                                  cf.data, (int)cf.size);
                free(cf.data);
                free(frame.payload);
                continue;
            }

            if (frame.opcode == WS_OP_PING) {
                ws_buf_t pong = ws_build_pong(frame.payload, frame.payload_len);
                start_async_write(PerHandleData, AFTER_WRITE_READ,
                                  pong.data, (int)pong.size);
                free(pong.data);
                free(frame.payload);
                continue;
            }

            /* 文本/二进制消息 → 调用用户回调 */
            if (PerHandleData->ws_handler && frame.payload) {
                char *reply = NULL;
                size_t reply_len = 0;
                PerHandleData->ws_handler(
                    (const char *)frame.payload, frame.payload_len,
                    &reply, &reply_len);

                if (reply && reply_len > 0) {
                    ws_buf_t tf = ws_build_text(reply, reply_len);
                    start_async_write(PerHandleData, AFTER_WRITE_READ,
                                      tf.data, (int)tf.size);
                    free(tf.data);
                } else {
                    /* 无回复，继续读 */
                    RESET_IO_FOR_RECV(PerIoData);
                    DWORD Flags2 = 0, dwRecv2 = 0;
                    WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                            &dwRecv2, &Flags2, &PerIoData->Overlapped, NULL);
                }
                free(reply);
            } else {
                /* 无回调或无 payload，继续读 */
                RESET_IO_FOR_RECV(PerIoData);
                DWORD Flags2 = 0, dwRecv2 = 0;
                WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                        &dwRecv2, &Flags2, &PerIoData->Overlapped, NULL);
            }
            free(frame.payload);
            continue;
        }

        /* ==== HTTP 请求路径 ==== */

        /* 判断是否收到完整的 HTTP 请求（含 \r\n\r\n） */
        if (!strstr(PerIoData->Buffer, "\r\n\r\n")) {
            /* 请求不完整：追加读取，不覆盖已收到的数据 */
            if (total_recv >= DATA_BUFSIZE - 1) {
                /* 请求头超缓冲区上限，直接关闭 */
                close_client(PerHandleData);
                continue;
            }
            PerHandleData->recv_total = total_recv;
            ZeroMemory(&PerIoData->Overlapped, sizeof(OVERLAPPED));
            PerIoData->DataBuf.buf = PerIoData->Buffer + total_recv; /* 追加位置 */
            PerIoData->DataBuf.len = DATA_BUFSIZE - 1 - total_recv;  /* 剩余容量 */
            PerIoData->Operation   = OP_READ;
            DWORD Flags = 0, dwRecv = 0;
            WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                    &dwRecv, &Flags, &PerIoData->Overlapped, NULL);
            continue;
        }
        /* 请求头完整，重置分包计数 */
        PerHandleData->recv_total = 0;

        /* 检查 Content-Length：如果有大 body，切换到 OP_BODY_READ 模式 */
        {
            char *hdr_end  = strstr(PerIoData->Buffer, "\r\n\r\n");
            int   hdr_len  = (int)(hdr_end - PerIoData->Buffer) + 4;
            long  cl       = get_content_length(PerIoData->Buffer);

            if (cl > MAX_BODY_SIZE) {
                /* 413 Content Too Large：先发响应，再 drain 入站数据，避免 TCP RST 覆盖响应 */
                static const char s413[] =
                    "HTTP/1.1 413 Content Too Large\r\n"
                    "Content-Length: 0\r\nConnection: close\r\n\r\n";
                start_async_write(PerHandleData, AFTER_WRITE_DRAIN_CLOSE,
                                  s413, (int)(sizeof(s413) - 1));
                continue;
            }

            int body_in_buf = (int)total_recv - hdr_len;
            if (cl > 0 && body_in_buf < (int)cl) {
                /* body 不完整，分配大缓冲区继续读 */
                int   full_sz = hdr_len + (int)cl;
                char *full    = (char *)malloc((size_t)full_sz + 1);
                if (!full) { close_client(PerHandleData); continue; }
                memcpy(full, PerIoData->Buffer, (size_t)total_recv);

                PerHandleData->full_buf      = full;
                PerHandleData->full_total    = full_sz;
                PerHandleData->full_received = (int)total_recv;

                PER_IO_OPERATION_DATA *rio = &PerHandleData->read_ion->data;
                ZeroMemory(&rio->Overlapped, sizeof(OVERLAPPED));
                int remaining0 = full_sz - (int)total_recv;
                int chunk0     = (remaining0 < DATA_BUFSIZE) ? remaining0 : DATA_BUFSIZE;
                rio->DataBuf.buf = full + (int)total_recv;
                rio->DataBuf.len = (DWORD)chunk0;
                rio->Operation   = OP_BODY_READ;
                DWORD FlagsB = 0, dwRecvB = 0;
                WSARecv(PerHandleData->Socket, &rio->DataBuf, 1,
                        &dwRecvB, &FlagsB, &rio->Overlapped, NULL);
                continue;
            }
        }

        /* body 完整（或无 body），直接分发 */
        dispatch_http(PerHandleData, PerIoData->Buffer);
    }
    return 0;
}


int main(void)
{
    /* UTF-8 控制台输出，配合 -fexec-charset=UTF-8 编译选项 */
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    WSADATA wsd;
    WSAStartup(MAKEWORD(2, 2), &wsd);

    pool_init();
    log_init();
    session_init();
    router_init();
    mw_init();
    ws_route_init();
    sf_init("./www", 10);    /* 静态文件根目录，每 10 秒扫描 */
    views_register();
    lua_engine_init("./scripts");  /* Lua 脚本目录 */

    HANDLE CompletionPort = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int nThreads = (int)si.dwNumberOfProcessors * 2;
    printf("Starting %d IOCP worker threads...\n", nThreads);
    for (int i = 0; i < nThreads; i++) {
        HANDLE h = CreateThread(NULL, 0, ProcessIO, CompletionPort, 0, NULL);
        if (h) CloseHandle(h);
    }

    SOCKET sListen = BindServerOverlapped(PORT);
    printf("Listening on port %d (plain HTTP)...\n", PORT);
    printf("Ctrl+C = 优雅关机  |  Ctrl+C x2 = 立即退出\n");
    printf("控制台命令: reload | status | quit\n");

    /* 初始化生命周期控制，注册控制台信号回调 */
    g_hCompPort = CompletionPort;
    g_sListen   = sListen;
    g_nWorkers  = nThreads;
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    /* 启动 stdin 命令线程（接受 reload / status / quit 等文本命令） */
    {
        HANDLE h = CreateThread(NULL, 0, stdin_cmd_thread, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }

    while (g_shutdown == 0) {
        SOCKET sClient = accept(sListen, 0, 0);
        if (sClient == INVALID_SOCKET) {
            if (g_shutdown != 0) break;   /* console_ctrl_handler 已关闭 sListen */
            continue;
        }

        InterlockedIncrement(&g_active_conn);   /* 新连接，计数递增 */

        LPPER_HANDLE_DATA PerHandleData = handle_alloc();
        if (!PerHandleData) {
            closesocket(sClient);
            InterlockedDecrement(&g_active_conn);
            continue;
        }
        PerHandleData->Socket = sClient;

        int nodelay = 1;
        setsockopt(sClient, IPPROTO_TCP, TCP_NODELAY,
                   (const char *)&nodelay, sizeof(nodelay));

        IO_NODE *read_ion = io_alloc();
        if (!read_ion) {
            closesocket(sClient);
            handle_free(PerHandleData);
            InterlockedDecrement(&g_active_conn);
            continue;
        }
        IO_NODE *write_ion = io_alloc();
        if (!write_ion) {
            io_free(read_ion);
            closesocket(sClient);
            handle_free(PerHandleData);
            InterlockedDecrement(&g_active_conn);
            continue;
        }

        PerHandleData->read_ion  = read_ion;
        PerHandleData->write_ion = write_ion;

        LPPER_IO_OPERATION_DATA PerIoData = &read_ion->data;
        PerIoData->DataBuf.buf = PerIoData->Buffer;
        PerIoData->DataBuf.len = DATA_BUFSIZE - 1;  /* 留 1 字节给 '\0' */
        PerIoData->Operation   = OP_READ;

        CreateIoCompletionPort((HANDLE)sClient, CompletionPort,
                               (ULONG_PTR)PerHandleData, 0);

        DWORD Flags = 0, dwRecv = 0;
        WSARecv(sClient, &PerIoData->DataBuf, 1, &dwRecv, &Flags,
                &PerIoData->Overlapped, NULL);
    }

    /* ---- 优雅 drain：等待已有连接自然结束 ---- */
    printf("[server] 已停止接受新连接，活跃连接数：%ld，等待中...\n",
           (long)g_active_conn);

    DWORD drain_start = GetTickCount();
    while (g_active_conn > 0) {
        if (GetTickCount() - drain_start > DRAIN_TIMEOUT_MS) {
            printf("[server] 等待超时（%ds），剩余 %ld 个连接将被强制关闭。\n",
                   DRAIN_TIMEOUT_MS / 1000, (long)g_active_conn);
            break;
        }
        Sleep(50);
    }

    /* 通知所有工作线程退出（链式传播，只发 1 次即可） */
    PostQueuedCompletionStatus(CompletionPort, 0, 0, NULL);
    Sleep(300);   /* 等工作线程完成当前 GQCS 并退出 */

    printf("[server] 关机完成。\n");
    closesocket(sListen);
    WSACleanup();
    return 0;
}
