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

#pragma comment(lib, "ws2_32.lib")

#define PORT         8080
#define DATA_BUFSIZE 8192
#define OP_READ      1
#define OP_WRITE     2      /* WSASend overlapped 异步写 */

/* 写完成后由 PER_HANDLE_DATA.after_write 指定后续动作 */
#define AFTER_WRITE_READ  1      /* 写完后投递下一次 WSARecv */
#define AFTER_WRITE_CLOSE 2      /* 写完后关闭连接 */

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
    int       after_write;     /* AFTER_WRITE_READ / AFTER_WRITE_CLOSE */
    IO_NODE  *read_ion;        /* 读 IO 节点 */
    IO_NODE  *write_ion;       /* 写 IO 节点（WSASend 用） */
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

static void close_client(LPPER_HANDLE_DATA phd)
{
    /*
     * 服务端主动发 FIN（正常 TCP 四次挥手），不使用 SO_LINGER=0 RST。
     * 好处双重：
     *   1. FIN 在内核将发送缓冲区数据全部送达后才发出，客户端能读到完整响应，
     *      避免 WSAECONNRESET (10054)。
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
            } else {
                close_client(PerHandleData);
            }
            continue;
        }

        /* --- 读操作完成（OP_READ）--- */

        /* 判断是否收到完整的 HTTP 请求（含 \r\n\r\n） */
        PerIoData->Buffer[BytesTransferred] = '\0';
        if (!strstr(PerIoData->Buffer, "\r\n\r\n")) {
            /* 请求还不完整，继续等待 */
            RESET_IO_FOR_RECV(PerIoData);
            DWORD Flags = 0, dwRecv = 0;
            WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                    &dwRecv, &Flags, &PerIoData->Overlapped, NULL);
            continue;
        }

        /* 发送 HTTP 响应，发完后关闭连接 */
        start_async_write(PerHandleData, AFTER_WRITE_CLOSE,
                          g_response, g_response_len);
    }
    return 0;
}


int main(void)
{
    WSADATA wsd;
    WSAStartup(MAKEWORD(2, 2), &wsd);

    pool_init();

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

    while (1) {
        SOCKET sClient = accept(sListen, 0, 0);
        if (sClient == INVALID_SOCKET) continue;

        LPPER_HANDLE_DATA PerHandleData = handle_alloc();
        if (!PerHandleData) { closesocket(sClient); continue; }
        PerHandleData->Socket = sClient;

        int nodelay = 1;
        setsockopt(sClient, IPPROTO_TCP, TCP_NODELAY,
                   (const char *)&nodelay, sizeof(nodelay));

        IO_NODE *read_ion = io_alloc();
        if (!read_ion) { closesocket(sClient); handle_free(PerHandleData); continue; }
        IO_NODE *write_ion = io_alloc();
        if (!write_ion) { io_free(read_ion); closesocket(sClient); handle_free(PerHandleData); continue; }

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

    closesocket(sListen);
    WSACleanup();
    return 0;
}
