#include <openssl/applink.c>  /* 必须在所有 OpenSSL 头之前，解决 Windows CRT BIO 桥接问题 */
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <WinSock2.h>
#include <Ws2tcpip.h>   /* sockaddr_in6 / in6addr_any */
#include <MSWSock.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* MinGW 9.2 的 ws2tcpip.h 缺少此宏，Windows SDK 固定值为 27 */
#ifndef IPV6_V6ONLY
#define IPV6_V6ONLY 27
#endif

#pragma comment(lib, "libssl.lib")
#pragma comment(lib, "libcrypto.lib")
#pragma comment(lib, "ws2_32.lib")

#define PORT         443
#define DATA_BUFSIZE 8192
#define MAXBUF       16384
#define OP_READ           1
#define OP_WRITE          2      /* WSASend overlapped 异步写 */

/* 写完成后由 PER_HANDLE_DATA.after_write 指定后续动作 */
#define AFTER_WRITE_READ  1      /* 写完后投递下一次 WSARecv */
#define AFTER_WRITE_CLOSE 2      /* 写完后关闭连接 */

/* 前向声明，允许 PER_HANDLE_DATA 提前引用 IO_NODE 指针 */
struct s_IO_NODE;
typedef struct s_IO_NODE IO_NODE;

/* 重置 PerIoData 准备下一次 WSARecv：只清 OVERLAPPED 头部（40字节），
 * 不清 Buffer（8192字节），因为 WSARecv 会完整覆盖它。
 * 相比 ZeroMemory(sizeof(PER_IO_OPERATION_DATA)) 每次省 ~8KB 内存写操作。 */
#define RESET_IO_FOR_RECV(p) \
    do { \
        ZeroMemory(&(p)->Overlapped, sizeof(OVERLAPPED)); \
        (p)->DataBuf.buf = (p)->Buffer; \
        (p)->DataBuf.len = DATA_BUFSIZE; \
        (p)->Operation   = OP_READ; \
    } while(0)

/* 预先计算响应长度，避免热路径 strlen */
#define HTTP_RESPONSE \
    "HTTP/1.1 200 OK\r\n" \
    "Content-Type: text/html\r\n" \
    "Server: DemoServer\r\n" \
    "Content-Length: 12\r\n" \
    "Connection: close\r\n" \
    "\r\n" \
    "Hello world!"
static const char  g_response[]   = HTTP_RESPONSE;
static const int   g_response_len = sizeof(g_response) - 1;


typedef struct
{
    OVERLAPPED Overlapped;
    WSABUF     DataBuf;
    CHAR       Buffer[DATA_BUFSIZE];
    DWORD      Operation;
} PER_IO_OPERATION_DATA, *LPPER_IO_OPERATION_DATA;


typedef struct
{
    SOCKET    Socket;
    SSL      *ssl;
    int       handshake_done;  /* 0 = TLS handshake in progress, 1 = complete */
    int       after_write;     /* AFTER_WRITE_READ / AFTER_WRITE_CLOSE */
    IO_NODE  *read_ion;        /* 读 IO 节点（写完后投递 WSARecv 用） */
    IO_NODE  *write_ion;       /* 写 IO 节点（WSASend 用） */
} PER_HANDLE_DATA, *LPPER_HANDLE_DATA;


/* ================================================================
 * 对象池（自旋临界区 + 侵入式单链表，O(1) 分配/归还）
 *
 * 原理：
 *   - 启动时预分配 POOL_SIZE 个节点，挂入侵入式链表。
 *   - alloc = 链表头弹出（O(1)），池耗尽时自动 malloc 扩容。
 *   - free  = 链表头压入（O(1)），节点不释放只归还池。
 *   - 相比 CRT heap：
 *       - 每个池独立锁，消除全局堆锁竞争。
 *       - 自旋计数 400 对极短临界区几乎无等待。
 *       - 节点重用，消除内存碎片，提升 CPU 缓存命中率。
 * ================================================================ */
#define POOL_SIZE 4096   /* 预热节点数，按预期并发峰值调整 */

/* 侵入式链表节点（必须是 wrapper 结构体的第一个成员） */
typedef struct _POOL_NODE { struct _POOL_NODE *next; } POOL_NODE;

typedef struct { POOL_NODE link; PER_HANDLE_DATA      data; } HANDLE_NODE;
/* s_IO_NODE 在前向声明中已 typedef 为 IO_NODE，这里给出完整定义 */
struct s_IO_NODE { POOL_NODE link; PER_IO_OPERATION_DATA data; };

static CRITICAL_SECTION g_handle_cs;
static HANDLE_NODE     *g_handle_head;
static CRITICAL_SECTION g_io_cs;
static IO_NODE         *g_io_head;

static void pool_init(void)
{
    /* SpinCount=400：短临界区先自旋，避免线程切换开销 */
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

    if (!n) {  /* 池耗尽，按需扩容，下次归还时自动入池 */
        n = (HANDLE_NODE *)malloc(sizeof(HANDLE_NODE));
        if (!n) return NULL;
    }
    ZeroMemory(&n->data, sizeof(PER_HANDLE_DATA));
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


/*
 * IOCP + SSL 正确架构说明
 * -------------------------
 * 直接用 SSL_set_fd() 绑定 overlapped socket 会失败：
 * OpenSSL 内部会尝试直接 read/write 那个 socket，但 IOCP 已经把
 * 收到的数据放进了我们自己的 buffer，两者冲突。
 *
 * 正确做法：使用 Memory BIO（内存 BIO）解耦 SSL 与网络 I/O：
 *   - rbio（读 BIO）：将 IOCP 收到的原始 TLS 字节 BIO_write 进来，
 *                    OpenSSL 从这里"读"数据。
 *   - wbio（写 BIO）：OpenSSL 把要发出的 TLS 字节写进去，
 *                    我们再 BIO_read 出来通过 send() 发给对端。
 */

/* forward declaration：start_async_write 内部需调用 close_client */
static void close_client(LPPER_HANDLE_DATA phd);

/*
 * 从 wbio 取出已加密的待发字节，通过 WSASend（overlapped）异步发出。
 * 工作线程不阻塞，写完成后 IOCP 通知，再根据 after_write 决定后续：
 *   AFTER_WRITE_READ  → 投递下一次 WSARecv（等待客户端下一包）
 *   AFTER_WRITE_CLOSE → 关闭连接
 * 若 wbio 无数据，跳过 WSASend，直接执行后续动作。
 */
static void start_async_write(LPPER_HANDLE_DATA phd, int after_write)
{
    PER_IO_OPERATION_DATA *wio  = &phd->write_ion->data;
    BIO                   *wbio = SSL_get_wbio(phd->ssl);
    int total = 0, n;
    while ((n = BIO_read(wbio, wio->Buffer + total,
                         DATA_BUFSIZE - total)) > 0)
        total += n;

    if (total == 0) {
        /* wbio 没有待发数据，直接执行后续动作 */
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

    ZeroMemory(&wio->Overlapped, sizeof(OVERLAPPED));
    wio->DataBuf.buf = wio->Buffer;
    wio->DataBuf.len = (ULONG)total;
    wio->Operation   = OP_WRITE;
    phd->after_write = after_write;

    DWORD dwSent = 0;
    WSASend(phd->Socket, &wio->DataBuf, 1, &dwSent, 0, &wio->Overlapped, NULL);
}

/* 关闭并释放一个客户端的所有资源 */
static void close_client(LPPER_HANDLE_DATA phd)
{
    SSL_free(phd->ssl);        /* SSL_free 同时释放绑定的 Memory BIO */

    /*
     * 服务端主动发 FIN（正常 TCP 四次挥手），不使用 SO_LINGER=0 RST。
     * 好处双重：
     *   1. FIN 在内核将发送缓冲区数据全部送达后才发出，客户端能读到完整响应。
     *   2. 服务端是主动关闭方 → 服务端 socket 进入 TIME_WAIT，
     *      客户端是被动关闭方 → 客户端临时端口立即释放，
     *      不会出现 WSAEADDRINUSE (10048) 临时端口耗尽问题。
     */
    shutdown(phd->Socket, SD_SEND);   /* 发 FIN，通知对端我方不再发送 */
    closesocket(phd->Socket);          /* 内核在后台完成四次挥手 */
    if (phd->read_ion)  io_free(phd->read_ion);
    if (phd->write_ion) io_free(phd->write_ion);
    handle_free(phd);
}


SOCKET BindServerOverlapped(int nPort)
{
    /* AF_INET6 + IPV6_V6ONLY=0 = 双栈 socket，同时接受 IPv4 和 IPv6 */
    SOCKET sServer = WSASocket(AF_INET6, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED);

    /* SO_REUSEADDR：允许服务端快速重启后立即绑定端口，
     * 即使上次的 socket 还在 TIME_WAIT 中（常见于测试时频繁重启）。 */
    int reuse = 1;
    setsockopt(sServer, SOL_SOCKET, SO_REUSEADDR,
               (const char *)&reuse, sizeof(reuse));

    struct sockaddr_in6 servAddr6;
    ZeroMemory(&servAddr6, sizeof(servAddr6));
    servAddr6.sin6_family = AF_INET6;
    servAddr6.sin6_port   = htons(nPort);
    servAddr6.sin6_addr   = in6addr_any;   /* :: = 监听所有 IPv6 地址 */

    /*
     * IPV6_V6ONLY = 0：让这一个 socket 同时接收 IPv4 和 IPv6 连接
     * （Windows 上默认 IPV6_V6ONLY=1，必须显式关闭才能双栈）
     */
    int v6only = 0;
    setsockopt(sServer, IPPROTO_IPV6, IPV6_V6ONLY,
               (const char *)&v6only, sizeof(v6only));

    bind(sServer, (struct sockaddr *)&servAddr6, sizeof(servAddr6));
    listen(sServer, SOMAXCONN);   /* SOMAXCONN 让系统选最大 backlog，避免高并发下 SYN 丢包 */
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

        if (!ok || BytesTransferred == 0) {
            if (PerHandleData) close_client(PerHandleData);
            continue;
        }

        /* --- 写操作完成（OP_WRITE）--- */
        if (PerIoData->Operation == OP_WRITE) {
            if (PerHandleData->after_write == AFTER_WRITE_READ) {
                /* 发送完毕，投递下一次读 */
                PER_IO_OPERATION_DATA *rio = &PerHandleData->read_ion->data;
                RESET_IO_FOR_RECV(rio);
                DWORD Flags = 0, dwRecv = 0;
                WSARecv(PerHandleData->Socket, &rio->DataBuf, 1,
                        &dwRecv, &Flags, &rio->Overlapped, NULL);
            } else {
                /* AFTER_WRITE_CLOSE：响应已发完，关闭连接 */
                close_client(PerHandleData);
            }
            continue;
        }

        /* --- 读操作完成（OP_READ）--- */

        /* 1. 将接收到的原始 TLS 字节喂给 OpenSSL */
        BIO_write(SSL_get_rbio(PerHandleData->ssl),
                  PerIoData->Buffer, (int)BytesTransferred);

        /* 2. TLS 握手阶段 */
        if (!PerHandleData->handshake_done) {
            int ret = SSL_accept(PerHandleData->ssl);

            if (ret != 1) {
                int ssl_err = SSL_get_error(PerHandleData->ssl, ret);
                if (ssl_err == SSL_ERROR_WANT_READ ||
                    ssl_err == SSL_ERROR_WANT_WRITE) {
                    /*
                     * 握手尚未完成：将已生成的响应（如 ServerHello+证书）
                     * 异步发出，发完后再等待客户端下一包握手数据。
                     * start_async_write 在 wbio 为空时会直接投递 WSARecv。
                     */
                    start_async_write(PerHandleData, AFTER_WRITE_READ);
                    continue;
                }
                fprintf(stderr, "SSL handshake failed (ssl_err=%d)\n", ssl_err);
                ERR_print_errors_fp(stderr);
                close_client(PerHandleData);
                continue;
            }

            /* 握手成功：先尝试读 SSL 层已经缓冲的应用数据。
             * TLS 1.3 场景下，客户端可能在发送 Finished 的同时附带
             * HTTP 请求，服务端在 SSL_accept 内部已经解密存入 SSL 缓冲区。
             * 若不在此处检查，post WSARecv 后客户端不再发数据 → 互等死锁。 */
            PerHandleData->handshake_done = 1;
            {
                char appbuf_e[MAXBUF];
                int  ne, got_early = 0;
                while ((ne = SSL_read(PerHandleData->ssl,
                                      appbuf_e, sizeof(appbuf_e) - 1)) > 0) {
                    got_early = 1;
                    appbuf_e[ne] = '\0';
                }
                if (got_early) {
                    /* 已有完整请求：发响应后关闭（同时把 server-Finished 一起发出）
                     * SSL_shutdown 将 close_notify 写入 wbio，与响应一同发出，
                     * 保证客户端能正常完成 TLS 关闭，不会以主动关闭方进入 TIME_WAIT。 */
                    SSL_write(PerHandleData->ssl, g_response, g_response_len);
                    SSL_shutdown(PerHandleData->ssl);
                    start_async_write(PerHandleData, AFTER_WRITE_CLOSE);
                } else {
                    /* 无早到请求：发 server-Finished/post-handshake 消息，再等 HTTP GET */
                    start_async_write(PerHandleData, AFTER_WRITE_READ);
                }
            }
            continue;
        }

        /* 3. 读取解密后的应用数据（HTTP 请求） */
        char appbuf[MAXBUF];
        int  n, got_data = 0;
        while ((n = SSL_read(PerHandleData->ssl, appbuf, sizeof(appbuf) - 1)) > 0) {
            got_data = 1;
            appbuf[n] = '\0';
        }

        /* 请求还不完整（例如 HTTP header 分多包到达），继续等待 */
        if (!got_data) {
            RESET_IO_FOR_RECV(PerIoData);
            DWORD Flags = 0, dwRecv = 0;
            WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                    &dwRecv, &Flags, &PerIoData->Overlapped, NULL);
            continue;
        }

        /* 4. 异步发送 HTTP 响应 + TLS close_notify，发完后关闭连接
         * SSL_shutdown 将 close_notify 追加进 wbio，start_async_write 会把
         * 响应数据和 close_notify 一次性发出，客户端收到 close_notify 后
         * 正常关闭 TLS，以被动方关闭 TCP → 服务端进入 TIME_WAIT，
         * 客户端临时端口立即释放，彻底解决 WinError 10048 端口耗尽问题。 */
        SSL_write(PerHandleData->ssl, g_response, g_response_len);
        SSL_shutdown(PerHandleData->ssl);
        start_async_write(PerHandleData, AFTER_WRITE_CLOSE);
    }
    return 0;
}


int main(void)
{
    /* --- 初始化 OpenSSL --- */
    SSL_library_init();
    OpenSSL_add_all_algorithms();
    SSL_load_error_strings();

    SSL_CTX *ctx = SSL_CTX_new(SSLv23_server_method());
    if (!ctx) {
        ERR_print_errors_fp(stderr);
        return 1;
    }
    /* 只允许 TLS 1.2 / TLS 1.3，禁止旧协议和 TLS 1.2 重协商 */
    SSL_CTX_set_options(ctx,
        SSL_OP_NO_SSLv2 | SSL_OP_NO_SSLv3 |
        SSL_OP_NO_TLSv1 | SSL_OP_NO_TLSv1_1 |
        SSL_OP_NO_RENEGOTIATION);
    /* 禁用 TLS 1.3 session ticket，避免 Windows schannel 客户端误报重协商 */
    SSL_CTX_set_num_tickets(ctx, 0);
    if (SSL_CTX_use_certificate_file(ctx, "localhost.crt", SSL_FILETYPE_PEM) <= 0 ||
        SSL_CTX_use_PrivateKey_file(ctx, "localhost-key.pem", SSL_FILETYPE_PEM) <= 0 ||
        !SSL_CTX_check_private_key(ctx)) {
        ERR_print_errors_fp(stderr);
        SSL_CTX_free(ctx);
        return 1;
    }

    /* --- 初始化 Winsock --- */
    WSADATA wsd;
    WSAStartup(MAKEWORD(2, 2), &wsd);

    /* --- 初始化对象池（在创建线程之前，确保池已就绪） --- */
    pool_init();

    /* --- 创建 IOCP 句柄 --- */
    HANDLE CompletionPort = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);

    /* --- 启动工作线程（CPU核数 × 2，IOCP 推荐值）
     * 当线程在 send() 上阻塞时，其余线程仍可处理完成队列，
     * 相比 ×1 减少 IOCP 完成事件积压。 --- */
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int nThreads = (int)si.dwNumberOfProcessors * 1;
    printf("Starting %d IOCP worker threads...\n", nThreads);
    for (int i = 0; i < nThreads; i++) {
        HANDLE h = CreateThread(NULL, 0, ProcessIO, CompletionPort, 0, NULL);
        if (h) CloseHandle(h);
    }

    SOCKET sListen = BindServerOverlapped(PORT);
    printf("Listening on port %d...\n", PORT);

    while (1) {
        SOCKET sClient = accept(sListen, 0, 0);
        if (sClient == INVALID_SOCKET) {
            /* accept 在端口压力大时可能短暂失败（WSAEWOULDBLOCK / WSAECONNRESET），
             * 直接 continue 等下一个，不要让服务端退出。 */
            continue;
        }

        LPPER_HANDLE_DATA PerHandleData = handle_alloc();  /* 从对象池取 */
        if (!PerHandleData) { closesocket(sClient); continue; }
        PerHandleData->Socket         = sClient;
        PerHandleData->handshake_done = 0;

        /*
         * 使用 Memory BIO：OpenSSL 不直接操作 socket，
         * 数据通过 BIO_write/BIO_read 在我们与 OpenSSL 之间传递。
         * SSL_set_bio 后 ssl 对象拥有两个 BIO 的生命周期。
         */
        /* 禁用 Nagle 算法，避免小包被合并导致握手延迟 */
        int nodelay = 1;
        setsockopt(sClient, IPPROTO_TCP, TCP_NODELAY,
                   (const char *)&nodelay, sizeof(nodelay));

        BIO *rbio = BIO_new(BIO_s_mem());
        BIO *wbio = BIO_new(BIO_s_mem());
        SSL *ssl  = SSL_new(ctx);
        SSL_set_bio(ssl, rbio, wbio);
        SSL_set_accept_state(ssl);
        PerHandleData->ssl = ssl;

        IO_NODE *read_ion = io_alloc();    /* 读 IO 节点 */
        if (!read_ion) { SSL_free(ssl); closesocket(sClient); handle_free(PerHandleData); continue; }
        IO_NODE *write_ion = io_alloc();   /* 写 IO 节点 */
        if (!write_ion) { io_free(read_ion); SSL_free(ssl); closesocket(sClient); handle_free(PerHandleData); continue; }

        PerHandleData->read_ion  = read_ion;
        PerHandleData->write_ion = write_ion;

        LPPER_IO_OPERATION_DATA PerIoData = &read_ion->data;
        PerIoData->DataBuf.buf = PerIoData->Buffer;
        PerIoData->DataBuf.len = DATA_BUFSIZE;
        PerIoData->Operation   = OP_READ;

        /* 关联 socket 到 IOCP，修复：原为 (DWORD)，64位下截断指针 */
        CreateIoCompletionPort((HANDLE)sClient, CompletionPort,
                               (ULONG_PTR)PerHandleData, 0);

        DWORD Flags = 0, dwRecv = 0;
        WSARecv(sClient, &PerIoData->DataBuf, 1, &dwRecv, &Flags,
                &PerIoData->Overlapped, NULL);
    }

    closesocket(sListen);
    SSL_CTX_free(ctx);
    WSACleanup();
    return 0;
}