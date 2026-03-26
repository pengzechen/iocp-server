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
#include "mod/gzip.h"
#include "mod/config.h"
#include "mod/db.h"
#include "views/views.h"

/* 全局配置，由 main() 最先调用 config_load() 填充 */
static server_config_t g_cfg;

/* MinGW 9.2 的 ws2tcpip.h 缺少此宏，Windows SDK 固定值为 27 */
#ifndef IPV6_V6ONLY
#define IPV6_V6ONLY 27
#endif

/* MinGW 9.2 的 MSWSock.h 可能缺少 AcceptEx 相关声明，手动补充 */
#ifndef WSAID_ACCEPTEX
#define WSAID_ACCEPTEX \
    {0xb5367df1,0xcbac,0x11cf,{0x95,0xca,0x00,0x80,0x5f,0x48,0xa1,0x92}}
#endif
#ifndef WSAID_GETACCEPTEXSOCKADDRS
#define WSAID_GETACCEPTEXSOCKADDRS \
    {0xb5367df2,0xcbac,0x11cf,{0x95,0xca,0x00,0x80,0x5f,0x48,0xa1,0x92}}
#endif

typedef BOOL (PASCAL *LPFN_ACCEPTEX_)(
    SOCKET sListenSocket, SOCKET sAcceptSocket,
    PVOID lpOutputBuffer, DWORD dwReceiveDataLength,
    DWORD dwLocalAddressLength, DWORD dwRemoteAddressLength,
    LPDWORD lpdwBytesReceived, LPOVERLAPPED lpOverlapped);

typedef void (PASCAL *LPFN_GETACCEPTEXSOCKADDRS_)(
    PVOID lpOutputBuffer, DWORD dwReceiveDataLength,
    DWORD dwLocalAddressLength, DWORD dwRemoteAddressLength,
    struct sockaddr **LocalSockaddr, LPINT LocalSockaddrLength,
    struct sockaddr **RemoteSockaddr, LPINT RemoteSockaddrLength);

#pragma comment(lib, "ws2_32.lib")

/* PORT 已移至 g_cfg.port，保留 DATA_BUFSIZE 为编译期常量（内嵌于结构体） */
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
#define OP_ACCEPT        5       /* AcceptEx 异步接入 */
/* ACCEPT_POOL_SZ 定义静态数组尺寸上限，实际投递数量用 g_cfg.accept_pool_size */
#define ACCEPT_POOL_SZ   32

/* AcceptEx 上下文：每个预投递的 accept 操作使用一个 */
typedef struct {
    OVERLAPPED  Overlapped;
    SOCKET      AcceptSocket;
    char        AddrBuf[(sizeof(SOCKADDR_IN6) + 16) * 2];
} ACCEPT_CONTEXT;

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
    ULONG         conn_id;         /* 单调递增连接 ID（异步 DB 弱引用） */
    int           after_write;     /* AFTER_WRITE_READ / AFTER_WRITE_CLOSE / AFTER_WRITE_CONTINUE */
    IO_NODE      *read_ion;        /* 读 IO 节点 */
    IO_NODE      *write_ion;       /* 写 IO 节点（WSASend 用） */
    int           is_websocket;    /* 0=HTTP, 1=WebSocket */
    ws_handler_fn ws_handler;      /* WebSocket 消息回调 */
    int           db_pending;      /* 1=DB 查询进行中，禁止重入 */
    /* 多块发送状态（静态文件 / 大响应） */
    char         *send_buf;        /* 待发缓冲区（malloc），NULL = 未使用 */
    int           send_total;      /* send_buf 总字节数 */
    int           send_offset;     /* 已发字节数 */
    HANDLE        hFile;           /* 大文件句柄，INVALID_HANDLE_VALUE = 未使用 */
    DWORD         file_remaining;  /* 文件剩余字节数 */
    DWORD         recv_total;      /* HTTP 请求已累积接收字节数（分包时使用） */
    int           keep_alive_final; /* 多块发送完毕后的最终动作（0=close, 1=keep-alive） */
    /* 大 body 接收状态（Content-Length > DATA_BUFSIZE 时使用） */
    char         *full_buf;        /* headers+body 合并缓冲区（malloc），NULL=未使用 */
    int           full_total;      /* full_buf 应填总字节数 */
    int           full_received;   /* 已写入 full_buf 的字节数 */
} PER_HANDLE_DATA, *LPPER_HANDLE_DATA;


/* ================================================================
 * 对象池（自旋临界区 + 侵入式单链表，O(1) 分配/归还）
 * ================================================================ */
/* POOL_SIZE 已移至 g_cfg.conn_pool_size */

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
    int pool_size = g_cfg.conn_pool_size;
    InitializeCriticalSectionAndSpinCount(&g_handle_cs, 400);
    InitializeCriticalSectionAndSpinCount(&g_io_cs,     400);
    for (int i = 0; i < pool_size; i++) {
        HANDLE_NODE *hn  = (HANDLE_NODE *)malloc(sizeof(HANDLE_NODE));
        if (hn)  { hn->link.next  = (POOL_NODE *)g_handle_head; g_handle_head = hn; }
        IO_NODE   *ion = (IO_NODE   *)malloc(sizeof(IO_NODE));
        if (ion) { ion->link.next = (POOL_NODE *)g_io_head;     g_io_head    = ion; }
    }
    printf("Pool initialized: %d HANDLE + %d IO nodes (%.1f KB)\n",
           pool_size, pool_size,
           (double)(pool_size * (sizeof(HANDLE_NODE) + sizeof(IO_NODE))) / 1024.0);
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
    n->data.conn_id = db_conn_id_next();
    db_conn_map_register(n->data.conn_id, &n->data);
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
static volatile LONG g_shutdown    = 0;   /* 0=运行  1=优雅关机中  2=强制 */
static volatile LONG g_active_conn = 0;   /* 当前活跃连接数 */
static HANDLE        g_hCompPort   = NULL;
static SOCKET        g_sListen     = INVALID_SOCKET;
static int           g_nWorkers    = 0;

static ACCEPT_CONTEXT              g_accept_ctx[ACCEPT_POOL_SZ];
static LPFN_ACCEPTEX_              g_pfnAcceptEx            = NULL;
static LPFN_GETACCEPTEXSOCKADDRS_  g_pfnGetAcceptExSockaddrs = NULL;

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

/* 前向声明 */
static void start_chunked_send(LPPER_HANDLE_DATA phd,
                                char *buf, int total,
                                HANDLE hFile, DWORD file_remaining);

/*
 * DB 回调用的发送函数：由 views_db.c / lua_db.c 通过 extern 调用。
 * 在 IOCP 工作线程上下文中执行（DB 事件已序列化，无竞态）。
 *
 * 取得 data 的所有权（必须是 malloc 分配），发送完毕后自动 free。
 * 调用方不得再 free(data)。
 */
void db_send_response(void *handle, int after, char *data, int len)
{
    LPPER_HANDLE_DATA phd = (LPPER_HANDLE_DATA)handle;
    phd->keep_alive_final = (after == AFTER_WRITE_READ) ? 1 : 0;
    start_chunked_send(phd, data, len, INVALID_HANDLE_VALUE, 0);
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
    /* 先从连接映射表移除，防止 DB 回调拿到已释放的指针 */
    db_conn_map_unregister(phd->conn_id);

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

    int ka    = req_should_keep_alive(&req);
    int after = ka ? AFTER_WRITE_READ : AFTER_WRITE_CLOSE;

    /* 注入连接上下文供异步 DB 查询使用 */
    req.conn_id     = PerHandleData->conn_id;
    req.after_write = after;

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
            start_async_write(PerHandleData, after,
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
            start_async_write(PerHandleData, after,
                              mw_out.data, (int)mw_out.size);
            free(mw_out.data);
            req_free(&req);
            return;
        }
    }

    /* ==== C 路由分发（优先匹配） ==== */
    view_fn fn = router_match(req.method, req.path, &req);
    if (fn) {
        res_buf_t buf = fn(&req);

        /* 异步 DB 查询已提交，view 返回哨兵值，不发送响应 */
        if (buf.data == (char *)(uintptr_t)1 && buf.size == 0) {
            PerHandleData->db_pending = 1;
            req_free(&req);
            return;
        }

        mw_run_after(&req, &buf);
        lua_mw_run_after(&req, &buf);
        res_buf_gzip_compress(&buf, req.accept_gzip, "text/html");
        start_async_write(PerHandleData, after,
                          buf.data, (int)buf.size);
        free(buf.data);
        req_free(&req);
        return;
    }

    /* ==== Lua 路由分发 ==== */
    {
        res_buf_t buf = lua_route_dispatch(&req);

        /* 异步 DB 查询已提交，Lua 路由返回哨兵值 */
        if (buf.data == (char *)(uintptr_t)1 && buf.size == 0) {
            PerHandleData->db_pending = 1;
            req_free(&req);
            return;
        }

        if (buf.data) {
            mw_run_after(&req, &buf);
            lua_mw_run_after(&req, &buf);
            res_buf_gzip_compress(&buf, req.accept_gzip, "text/html");
            start_async_write(PerHandleData, after,
                              buf.data, (int)buf.size);
            free(buf.data);
            req_free(&req);
            return;
        }
    }

    /* ==== 静态文件服务 ==== */
    char if_nm[256] = {0};
    req_get_param(&req, "If-None-Match", if_nm);
    sf_result_t fr = sf_serve(req.path, ka, req.accept_gzip, if_nm);
    if (fr.found) {
        PerHandleData->keep_alive_final = ka;
        if (fr.not_modified) {
            /* 304 Not Modified — 仅发送响应头，无 body */
            start_async_write(PerHandleData, after,
                              fr.header, fr.header_len);
            free(fr.header);
        } else if (fr.is_large) {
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


/* ================================================================
 * AcceptEx 辅助函数
 * ================================================================ */

/* 通过 WSAIoctl 获取 AcceptEx / GetAcceptExSockaddrs 函数指针 */
static int load_accept_ex_funcs(SOCKET s)
{
    DWORD dwBytes = 0;

    GUID guidAcceptEx = WSAID_ACCEPTEX;
    if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER,
                 &guidAcceptEx, sizeof(guidAcceptEx),
                 &g_pfnAcceptEx, sizeof(g_pfnAcceptEx),
                 &dwBytes, NULL, NULL) == SOCKET_ERROR)
        return -1;

    GUID guidGetSockaddrs = WSAID_GETACCEPTEXSOCKADDRS;
    if (WSAIoctl(s, SIO_GET_EXTENSION_FUNCTION_POINTER,
                 &guidGetSockaddrs, sizeof(guidGetSockaddrs),
                 &g_pfnGetAcceptExSockaddrs, sizeof(g_pfnGetAcceptExSockaddrs),
                 &dwBytes, NULL, NULL) == SOCKET_ERROR)
        return -1;

    return 0;
}

/* 投递一个 AcceptEx 异步操作 */
static void post_accept(ACCEPT_CONTEXT *ctx)
{
    ZeroMemory(&ctx->Overlapped, sizeof(OVERLAPPED));
    ctx->AcceptSocket = WSASocket(AF_INET6, SOCK_STREAM, 0,
                                  NULL, 0, WSA_FLAG_OVERLAPPED);
    if (ctx->AcceptSocket == INVALID_SOCKET) return;

    DWORD dwBytes = 0;
    BOOL ok = g_pfnAcceptEx(
        g_sListen,
        ctx->AcceptSocket,
        ctx->AddrBuf,
        0,                              /* 不在 accept 时接收数据 */
        sizeof(SOCKADDR_IN6) + 16,
        sizeof(SOCKADDR_IN6) + 16,
        &dwBytes,
        &ctx->Overlapped);

    if (!ok && WSAGetLastError() != ERROR_IO_PENDING) {
        closesocket(ctx->AcceptSocket);
        ctx->AcceptSocket = INVALID_SOCKET;
    }
}

/* AcceptEx 完成：初始化新连接并投递首次 WSARecv */
static void on_accept_complete(ACCEPT_CONTEXT *ctx)
{
    SOCKET sClient = ctx->AcceptSocket;
    ctx->AcceptSocket = INVALID_SOCKET;

    /* 关机中：拒绝新连接，不再补投 */
    if (g_shutdown != 0) {
        closesocket(sClient);
        return;
    }

    /* 补投下一个 AcceptEx（尽早补投以减少 accept 空窗） */
    post_accept(ctx);

    /* 让 accepted socket 继承 listen socket 的属性（AcceptEx 要求） */
    setsockopt(sClient, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT,
               (const char *)&g_sListen, sizeof(g_sListen));

    InterlockedIncrement(&g_active_conn);

    LPPER_HANDLE_DATA PerHandleData = handle_alloc();
    if (!PerHandleData) {
        closesocket(sClient);
        InterlockedDecrement(&g_active_conn);
        return;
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
        return;
    }
    IO_NODE *write_ion = io_alloc();
    if (!write_ion) {
        io_free(read_ion);
        closesocket(sClient);
        handle_free(PerHandleData);
        InterlockedDecrement(&g_active_conn);
        return;
    }

    PerHandleData->read_ion  = read_ion;
    PerHandleData->write_ion = write_ion;

    /* 关联到 IOCP */
    CreateIoCompletionPort((HANDLE)sClient, g_hCompPort,
                           (ULONG_PTR)PerHandleData, 0);

    /* 投递首次 WSARecv */
    LPPER_IO_OPERATION_DATA PerIoData = &read_ion->data;
    PerIoData->DataBuf.buf = PerIoData->Buffer;
    PerIoData->DataBuf.len = DATA_BUFSIZE - 1;
    PerIoData->Operation   = OP_READ;

    DWORD Flags = 0, dwRecv = 0;
    WSARecv(sClient, &PerIoData->DataBuf, 1, &dwRecv, &Flags,
            &PerIoData->Overlapped, NULL);
}


/* ================================================================
 * IOCP 完成事件处理函数（从 ProcessIO 主循环中拆分）
 * ================================================================ */

/* 写操作完成：根据 after_write 决定后续动作 */
static void on_write_complete(LPPER_HANDLE_DATA phd,
                              LPPER_IO_OPERATION_DATA pio,
                              DWORD bytes)
{
    (void)pio; (void)bytes;

    if (phd->after_write == AFTER_WRITE_READ) {
        PER_IO_OPERATION_DATA *rio = &phd->read_ion->data;
        RESET_IO_FOR_RECV(rio);
        DWORD Flags = 0, dwRecv = 0;
        WSARecv(phd->Socket, &rio->DataBuf, 1,
                &dwRecv, &Flags, &rio->Overlapped, NULL);
        return;
    }

    if (phd->after_write == AFTER_WRITE_CONTINUE) {
        PER_IO_OPERATION_DATA *wio = &phd->write_ion->data;

        /* 阶段1：send_buf 中还有剩余数据 */
        if (phd->send_offset < phd->send_total) {
            int remain = phd->send_total - phd->send_offset;
            int chunk  = (remain < DATA_BUFSIZE) ? remain : DATA_BUFSIZE;
            memcpy(wio->Buffer, phd->send_buf + phd->send_offset, chunk);
            phd->send_offset += chunk;

            ZeroMemory(&wio->Overlapped, sizeof(OVERLAPPED));
            wio->DataBuf.buf = wio->Buffer;
            wio->DataBuf.len = (ULONG)chunk;
            wio->Operation   = OP_WRITE;
            DWORD dwSent = 0;
            WSASend(phd->Socket, &wio->DataBuf, 1,
                    &dwSent, 0, &wio->Overlapped, NULL);
            return;
        }
        /* 阶段2：从文件读取下一块 */
        if (phd->hFile != INVALID_HANDLE_VALUE && phd->file_remaining > 0) {
            DWORD to_read = (phd->file_remaining < DATA_BUFSIZE)
                            ? phd->file_remaining : DATA_BUFSIZE;
            DWORD bytesRead = 0;
            ReadFile(phd->hFile, wio->Buffer, to_read, &bytesRead, NULL);

            if (bytesRead > 0) {
                phd->file_remaining -= bytesRead;
                ZeroMemory(&wio->Overlapped, sizeof(OVERLAPPED));
                wio->DataBuf.buf = wio->Buffer;
                wio->DataBuf.len = (ULONG)bytesRead;
                wio->Operation   = OP_WRITE;
                DWORD dwSent = 0;
                WSASend(phd->Socket, &wio->DataBuf, 1,
                        &dwSent, 0, &wio->Overlapped, NULL);
            } else {
                close_client(phd);
            }
            return;
        }
        /* 阶段3：全部发送完毕 */
        if (phd->send_buf) { free(phd->send_buf); phd->send_buf = NULL; }
        if (phd->hFile != INVALID_HANDLE_VALUE) {
            CloseHandle(phd->hFile);
            phd->hFile = INVALID_HANDLE_VALUE;
        }
        /* keep-alive：发完后投递下一次读，而不是关闭 */
        if (phd->keep_alive_final) {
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

    if (phd->after_write == AFTER_WRITE_DRAIN_CLOSE) {
        /* 413 已发送，关闭发送方向，然后投递 WSARecv 丢弃剩余 body */
        shutdown(phd->Socket, SD_SEND);
        PER_IO_OPERATION_DATA *rio = &phd->read_ion->data;
        ZeroMemory(&rio->Overlapped, sizeof(OVERLAPPED));
        rio->DataBuf.buf = rio->Buffer;
        rio->DataBuf.len = DATA_BUFSIZE;
        rio->Operation   = OP_DRAIN;
        DWORD FlagsDr = 0, dwRecvDr = 0;
        WSARecv(phd->Socket, &rio->DataBuf, 1,
                &dwRecvDr, &FlagsDr, &rio->Overlapped, NULL);
        return;
    }

    /* AFTER_WRITE_CLOSE 或未知值 */
    close_client(phd);
}

/* 丢弃模式：将入站数据读光后关闭 */
static void on_drain(LPPER_HANDLE_DATA phd,
                     LPPER_IO_OPERATION_DATA pio,
                     DWORD bytes)
{
    if (bytes == 0) {
        close_client(phd);
        return;
    }
    /* 还有数据，继续丢弃 */
    ZeroMemory(&pio->Overlapped, sizeof(OVERLAPPED));
    pio->DataBuf.buf = pio->Buffer;
    pio->DataBuf.len = DATA_BUFSIZE;
    pio->Operation   = OP_DRAIN;
    DWORD Flags = 0, dwRecv = 0;
    WSARecv(phd->Socket, &pio->DataBuf, 1,
            &dwRecv, &Flags, &pio->Overlapped, NULL);
}

/* 大 body 接收中：分块读取直到全部到齐 */
static void on_body_read(LPPER_HANDLE_DATA phd,
                         LPPER_IO_OPERATION_DATA pio,
                         DWORD bytes)
{
    (void)pio;
    phd->full_received += (int)bytes;

    if (phd->full_received < phd->full_total) {
        PER_IO_OPERATION_DATA *rio = &phd->read_ion->data;
        ZeroMemory(&rio->Overlapped, sizeof(OVERLAPPED));
        int remaining = phd->full_total - phd->full_received;
        int chunk     = (remaining < DATA_BUFSIZE) ? remaining : DATA_BUFSIZE;
        rio->DataBuf.buf = phd->full_buf + phd->full_received;
        rio->DataBuf.len = (DWORD)chunk;
        rio->Operation   = OP_BODY_READ;
        DWORD Flags = 0, dwRecv = 0;
        WSARecv(phd->Socket, &rio->DataBuf, 1,
                &dwRecv, &Flags, &rio->Overlapped, NULL);
        return;
    }

    /* 全部 body 到齐，分发 */
    char *full = phd->full_buf;
    full[phd->full_total] = '\0';
    phd->full_buf      = NULL;
    phd->full_total    = 0;
    phd->full_received = 0;
    dispatch_http(phd, full);
    free(full);
}

/* WebSocket 帧处理 */
static void on_ws_frame(LPPER_HANDLE_DATA phd,
                        LPPER_IO_OPERATION_DATA pio,
                        DWORD bytes)
{
    ws_frame_t frame;
    int rc = ws_parse_frame((unsigned char *)pio->Buffer, bytes, &frame);
    if (rc != 0) {
        close_client(phd);
        return;
    }

    if (frame.opcode == WS_OP_CLOSE) {
        ws_buf_t cf = ws_build_close();
        start_async_write(phd, AFTER_WRITE_CLOSE, cf.data, (int)cf.size);
        free(cf.data);
        free(frame.payload);
        return;
    }

    if (frame.opcode == WS_OP_PING) {
        ws_buf_t pong = ws_build_pong(frame.payload, frame.payload_len);
        start_async_write(phd, AFTER_WRITE_READ, pong.data, (int)pong.size);
        free(pong.data);
        free(frame.payload);
        return;
    }

    /* 文本/二进制消息 → 调用用户回调 */
    if (phd->ws_handler && frame.payload) {
        char *reply = NULL;
        size_t reply_len = 0;
        phd->ws_handler((const char *)frame.payload, frame.payload_len,
                        &reply, &reply_len);

        if (reply && reply_len > 0) {
            ws_buf_t tf = ws_build_text(reply, reply_len);
            start_async_write(phd, AFTER_WRITE_READ, tf.data, (int)tf.size);
            free(tf.data);
        } else {
            RESET_IO_FOR_RECV(pio);
            DWORD Flags = 0, dwRecv = 0;
            WSARecv(phd->Socket, &pio->DataBuf, 1,
                    &dwRecv, &Flags, &pio->Overlapped, NULL);
        }
        free(reply);
    } else {
        RESET_IO_FOR_RECV(pio);
        DWORD Flags = 0, dwRecv = 0;
        WSARecv(phd->Socket, &pio->DataBuf, 1,
                &dwRecv, &Flags, &pio->Overlapped, NULL);
    }
    free(frame.payload);
}

/* HTTP 读完成：分包追加、Content-Length 校验、大 body 切换、dispatch */
static void on_http_read(LPPER_HANDLE_DATA phd,
                         LPPER_IO_OPERATION_DATA pio,
                         DWORD bytes)
{
    DWORD total_recv = phd->recv_total + bytes;
    pio->Buffer[total_recv] = '\0';

    /* 判断是否收到完整的 HTTP 请求（含 \r\n\r\n） */
    if (!strstr(pio->Buffer, "\r\n\r\n")) {
        if (total_recv >= DATA_BUFSIZE - 1) {
            close_client(phd);
            return;
        }
        phd->recv_total = total_recv;
        ZeroMemory(&pio->Overlapped, sizeof(OVERLAPPED));
        pio->DataBuf.buf = pio->Buffer + total_recv;
        pio->DataBuf.len = DATA_BUFSIZE - 1 - total_recv;
        pio->Operation   = OP_READ;
        DWORD Flags = 0, dwRecv = 0;
        WSARecv(phd->Socket, &pio->DataBuf, 1,
                &dwRecv, &Flags, &pio->Overlapped, NULL);
        return;
    }
    phd->recv_total = 0;

    /* 检查 Content-Length：如果有大 body，切换到 OP_BODY_READ 模式 */
    {
        char *hdr_end = strstr(pio->Buffer, "\r\n\r\n");
        int   hdr_len = (int)(hdr_end - pio->Buffer) + 4;
        long  cl      = get_content_length(pio->Buffer);

        if (cl > g_cfg.max_body_size) {
            static const char s413[] =
                "HTTP/1.1 413 Content Too Large\r\n"
                "Content-Length: 0\r\nConnection: close\r\n\r\n";
            start_async_write(phd, AFTER_WRITE_DRAIN_CLOSE,
                              s413, (int)(sizeof(s413) - 1));
            return;
        }

        int body_in_buf = (int)total_recv - hdr_len;
        if (cl > 0 && body_in_buf < (int)cl) {
            int   full_sz = hdr_len + (int)cl;
            char *full    = (char *)malloc((size_t)full_sz + 1);
            if (!full) { close_client(phd); return; }
            memcpy(full, pio->Buffer, (size_t)total_recv);

            phd->full_buf      = full;
            phd->full_total    = full_sz;
            phd->full_received = (int)total_recv;

            PER_IO_OPERATION_DATA *rio = &phd->read_ion->data;
            ZeroMemory(&rio->Overlapped, sizeof(OVERLAPPED));
            int remaining0 = full_sz - (int)total_recv;
            int chunk0     = (remaining0 < DATA_BUFSIZE) ? remaining0 : DATA_BUFSIZE;
            rio->DataBuf.buf = full + (int)total_recv;
            rio->DataBuf.len = (DWORD)chunk0;
            rio->Operation   = OP_BODY_READ;
            DWORD Flags = 0, dwRecv = 0;
            WSARecv(phd->Socket, &rio->DataBuf, 1,
                    &dwRecv, &Flags, &rio->Overlapped, NULL);
            return;
        }
    }

    dispatch_http(phd, pio->Buffer);
}


/* ================================================================
 * ProcessIO — IOCP 工作线程主循环（dispatch 骨架）
 * ================================================================ */
DWORD WINAPI ProcessIO(LPVOID lpParam)
{
    HANDLE                  CompletionPort = (HANDLE)lpParam;
    DWORD                   BytesTransferred;
    ULONG_PTR               CompletionKey;
    LPOVERLAPPED            lpOverlapped;

    while (1) {
        BOOL ok = GetQueuedCompletionStatus(
            CompletionPort,
            &BytesTransferred,
            &CompletionKey,
            &lpOverlapped,
            INFINITE);

        /* 退出信号 */
        if (ok && CompletionKey == 0 && lpOverlapped == NULL) {
            PostQueuedCompletionStatus(g_hCompPort, 0, 0, NULL);
            return 0;
        }

        /* AcceptEx 完成事件（CompletionKey == 1 是 listen socket 的标记） */
        if (CompletionKey == 1) {
            if (ok) {
                ACCEPT_CONTEXT *ctx = CONTAINING_RECORD(lpOverlapped,
                                                        ACCEPT_CONTEXT,
                                                        Overlapped);
                on_accept_complete(ctx);
            }
            continue;
        }

        /* DB 异步查询完成事件 */
        if (CompletionKey == (ULONG_PTR)DB_COMPLETION_KEY) {
            db_completion_t *db = (db_completion_t *)lpOverlapped;
            LPPER_HANDLE_DATA phd =
                (LPPER_HANDLE_DATA)db_conn_map_lookup(db->conn_id);

            if (phd == NULL) {
                /* 连接已断开，丢弃结果 */
                db_result_free(&db->result);
                if (db->user_data) free(db->user_data);
            } else {
                phd->db_pending = 0;
                if (db->callback) {
                    db->callback(phd, db->after_write,
                                 &db->result, db->user_data);
                }
                db_result_free(&db->result);
            }
            free(db);
            continue;
        }

        LPPER_HANDLE_DATA       PerHandleData = (LPPER_HANDLE_DATA)CompletionKey;
        LPPER_IO_OPERATION_DATA PerIoData      = (LPPER_IO_OPERATION_DATA)lpOverlapped;

        if (!ok || BytesTransferred == 0) {
            if (PerHandleData) close_client(PerHandleData);
            continue;
        }

        switch (PerIoData->Operation) {
        case OP_WRITE:
            on_write_complete(PerHandleData, PerIoData, BytesTransferred);
            break;
        case OP_DRAIN:
            on_drain(PerHandleData, PerIoData, BytesTransferred);
            break;
        case OP_BODY_READ:
            on_body_read(PerHandleData, PerIoData, BytesTransferred);
            break;
        case OP_READ:
            if (PerHandleData->is_websocket)
                on_ws_frame(PerHandleData, PerIoData, BytesTransferred);
            else
                on_http_read(PerHandleData, PerIoData, BytesTransferred);
            break;
        default:
            close_client(PerHandleData);
            break;
        }
    }
    return 0;
}


int main(int argc, char *argv[])
{
    /* UTF-8 控制台输出，配合 -fexec-charset=UTF-8 编译选项 */
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    WSADATA wsd;
    WSAStartup(MAKEWORD(2, 2), &wsd);

    /* argv[1] 为可选的 config.lua 路径；未传则自动在 exe 目录生成/加载 */
    const char *cfg_path = (argc > 1) ? argv[1] : NULL;
    config_load(&g_cfg, cfg_path);
    config_dump(&g_cfg);

    pool_init();
    log_configure(g_cfg.log_file, g_cfg.log_level);
    log_init();
    session_init();
    router_init();
    mw_init();
    ws_route_init();
    sf_init(g_cfg.www_root, g_cfg.static_scan_interval);
    views_register();
    lua_engine_init(g_cfg.scripts_dir);

    HANDLE CompletionPort = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);

    /* 初始化异步 DB 模块（依赖 CompletionPort） */
    if (db_init(g_cfg.db_path, g_cfg.db_pool_min, g_cfg.db_pool_max,
                CompletionPort) != 0) {
        fprintf(stderr, "[server] db_init failed, exiting\n");
        WSACleanup();
        return 1;
    }

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int nThreads = g_cfg.iocp_threads > 0
                   ? g_cfg.iocp_threads
                   : (int)si.dwNumberOfProcessors * 2;
    printf("Starting %d IOCP worker threads...\n", nThreads);
    for (int i = 0; i < nThreads; i++) {
        HANDLE h = CreateThread(NULL, 0, ProcessIO, CompletionPort, 0, NULL);
        if (h) CloseHandle(h);
    }

    SOCKET sListen = BindServerOverlapped(g_cfg.port);
    printf("Listening on port %d (plain HTTP)...\n", g_cfg.port);
    printf("Ctrl+C = 优雅关机  |  Ctrl+C x2 = 立即退出\n");
    printf("控制台命令: reload | status | quit\n");

    /* 初始化生命周期控制，注册控制台信号回调 */
    g_hCompPort = CompletionPort;
    g_sListen   = sListen;
    g_nWorkers  = nThreads;
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    /* 获取 AcceptEx 函数指针 */
    if (load_accept_ex_funcs(sListen) != 0) {
        fprintf(stderr, "Failed to load AcceptEx functions.\n");
        closesocket(sListen);
        WSACleanup();
        return 1;
    }

    /* 将 listen socket 关联到 IOCP（CompletionKey = 1 区分 accept 事件） */
    CreateIoCompletionPort((HANDLE)sListen, CompletionPort, (ULONG_PTR)1, 0);

    /* 预投递 g_cfg.accept_pool_size 个 AcceptEx（上限 ACCEPT_POOL_SZ=32） */
    int n_accept = g_cfg.accept_pool_size;
    for (int i = 0; i < n_accept; i++)
        post_accept(&g_accept_ctx[i]);

    printf("AcceptEx pool: %d pre-posted accepts\n", n_accept);

    /* 启动 stdin 命令线程（接受 reload / status / quit 等文本命令） */
    {
        HANDLE h = CreateThread(NULL, 0, stdin_cmd_thread, NULL, 0, NULL);
        if (h) CloseHandle(h);
    }

    /* 主线程等待关机信号 */
    while (g_shutdown == 0)
        Sleep(100);

    /* ---- 优雅 drain：等待已有连接自然结束 ---- */
    printf("[server] 已停止接受新连接，活跃连接数：%ld，等待中...\n",
           (long)g_active_conn);

    DWORD drain_timeout_ms = (DWORD)(g_cfg.drain_timeout_sec * 1000);
    DWORD drain_start = GetTickCount();
    while (g_active_conn > 0) {
        if (GetTickCount() - drain_start > drain_timeout_ms) {
            printf("[server] 等待超时（%ds），剩余 %ld 个连接将被强制关闭。\n",
                   g_cfg.drain_timeout_sec, (long)g_active_conn);
            break;
        }
        Sleep(50);
    }

    /* 通知所有工作线程退出（链式传播，只发 1 次即可） */
    PostQueuedCompletionStatus(CompletionPort, 0, 0, NULL);
    Sleep(300);   /* 等工作线程完成当前 GQCS 并退出 */

    printf("[server] 关机完成。\n");
    db_shutdown();
    closesocket(sListen);
    WSACleanup();
    return 0;
}
