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
#define OP_READ      1


typedef struct
{
    OVERLAPPED Overlapped;
    WSABUF     DataBuf;
    CHAR       Buffer[DATA_BUFSIZE];
    DWORD      Operation;
} PER_IO_OPERATION_DATA, *LPPER_IO_OPERATION_DATA;


typedef struct
{
    SOCKET  Socket;
    SSL    *ssl;
    int     handshake_done;  /* 0 = TLS handshake in progress, 1 = complete */
} PER_HANDLE_DATA, *LPPER_HANDLE_DATA;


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

/* 把 wbio 里所有待发字节同步发送给对端 */
static void flush_write_bio(LPPER_HANDLE_DATA phd)
{
    char buf[DATA_BUFSIZE];
    int  n;
    BIO *wbio = SSL_get_wbio(phd->ssl);
    while ((n = BIO_read(wbio, buf, sizeof(buf))) > 0) {
        int sent = 0;
        while (sent < n) {
            int r = send(phd->Socket, buf + sent, n - sent, 0);
            if (r <= 0) return;
            sent += r;
        }
    }
}

/* 关闭并释放一个客户端的所有资源 */
static void close_client(LPPER_HANDLE_DATA phd, LPPER_IO_OPERATION_DATA pio)
{
    SSL_shutdown(phd->ssl);
    flush_write_bio(phd);
    SSL_free(phd->ssl);        /* SSL_free 同时释放 Memory BIO */
    closesocket(phd->Socket);
    free(pio);
    free(phd);
}


SOCKET BindServerOverlapped(int nPort)
{
    /* AF_INET6 + IPV6_V6ONLY=0 = 双栈 socket，同时接受 IPv4 和 IPv6 */
    SOCKET sServer = WSASocket(AF_INET6, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED);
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
    listen(sServer, 200);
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
            (PULONG_PTR)&PerHandleData,   /* 修复：原为 (LPDWORD)，64位下会截断指针 */
            (LPOVERLAPPED *)&PerIoData,
            INFINITE);

        if (!ok || BytesTransferred == 0) {
            printf("Client disconnected or I/O error (WSA=%d), closing.\n",
                   WSAGetLastError());
            /* PerHandleData/PerIoData 在 GetQueuedCompletionStatus 失败时可能为 NULL */
            if (PerHandleData && PerIoData)
                close_client(PerHandleData, PerIoData);
            continue;
        }

        /* 1. 将 IOCP 收到的原始 TLS 字节喂给 OpenSSL */
        BIO_write(SSL_get_rbio(PerHandleData->ssl),
                  PerIoData->Buffer, (int)BytesTransferred);

        /* 2. TLS 握手阶段 */
        if (!PerHandleData->handshake_done) {
            int ret = SSL_accept(PerHandleData->ssl);

            /*
             * 关键：无论 SSL_accept 成功还是 WANT_READ，都必须立即 flush。
             * 握手完成时 wbio 里有服务端的 Finished + NewSessionTicket，
             * 不发出去浏览器会一直等待并触发重协商(renegotiation)导致失败。
             */
            flush_write_bio(PerHandleData);

            if (ret != 1) {
                int ssl_err = SSL_get_error(PerHandleData->ssl, ret);
                if (ssl_err == SSL_ERROR_WANT_READ ||
                    ssl_err == SSL_ERROR_WANT_WRITE) {
                    /* 握手尚未完成，等待对端下一个握手包 */
                    ZeroMemory(PerIoData, sizeof(PER_IO_OPERATION_DATA));
                    PerIoData->DataBuf.buf = PerIoData->Buffer;
                    PerIoData->DataBuf.len = DATA_BUFSIZE;
                    PerIoData->Operation   = OP_READ;
                    DWORD Flags = 0, dwRecv = 0;
                    WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                            &dwRecv, &Flags, &PerIoData->Overlapped, NULL);
                    continue;
                }
                /* 握手失败 */
                fprintf(stderr, "SSL handshake failed (ssl_err=%d)\n", ssl_err);
                ERR_print_errors_fp(stderr);
                close_client(PerHandleData, PerIoData);
                continue;
            }

            /* 握手成功，再次 flush 确保所有 post-handshake 消息（如 NewSessionTicket）已发出 */
            PerHandleData->handshake_done = 1;
            flush_write_bio(PerHandleData);
            // printf("TLS handshake OK, protocol=%s cipher=%s\n",
            //        SSL_get_version(PerHandleData->ssl),
            //        SSL_get_cipher(PerHandleData->ssl));
            ZeroMemory(PerIoData, sizeof(PER_IO_OPERATION_DATA));
            PerIoData->DataBuf.buf = PerIoData->Buffer;
            PerIoData->DataBuf.len = DATA_BUFSIZE;
            PerIoData->Operation   = OP_READ;
            DWORD Flags2 = 0, dwRecv2 = 0;
            WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                    &dwRecv2, &Flags2, &PerIoData->Overlapped, NULL);
            continue;
        }

        /* 3. 读取解密后的应用数据（HTTP 请求） */
        char appbuf[MAXBUF];
        int  n;
        int  got_data = 0;
        while ((n = SSL_read(PerHandleData->ssl, appbuf, sizeof(appbuf) - 1)) > 0) {
            got_data = 1;
            appbuf[n] = '\0';
            // printf("Received:\n%s\n", appbuf);
        }

        /* 如果还没收到完整请求，继续等待 */
        if (!got_data) {
            ZeroMemory(PerIoData, sizeof(PER_IO_OPERATION_DATA));
            PerIoData->DataBuf.buf = PerIoData->Buffer;
            PerIoData->DataBuf.len = DATA_BUFSIZE;
            PerIoData->Operation   = OP_READ;
            DWORD Flags3 = 0, dwRecv3 = 0;
            WSARecv(PerHandleData->Socket, &PerIoData->DataBuf, 1,
                    &dwRecv3, &Flags3, &PerIoData->Overlapped, NULL);
            continue;
        }

        /* 4. 发送 HTTP 响应 */
        const char *response =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/html\r\n"
            "Server: DemoServer\r\n"
            "Content-Length: 12\r\n"
            "Connection: close\r\n"
            "\r\n"
            "Hello world!";
        SSL_write(PerHandleData->ssl, response, (int)strlen(response));
        flush_write_bio(PerHandleData);

        close_client(PerHandleData, PerIoData);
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

    /* --- 创建 IOCP 句柄 --- */
    HANDLE CompletionPort = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);

    /* --- 启动工作线程（CPU核数 × 2，IOCP 推荐值） --- */
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int nThreads = (int)si.dwNumberOfProcessors * 1;
    // int nThreads = 4;
    printf("Starting %d IOCP worker threads...\n", nThreads);
    for (int i = 0; i < nThreads; i++) {
        HANDLE h = CreateThread(NULL, 0, ProcessIO, CompletionPort, 0, NULL);
        if (h) CloseHandle(h);
    }

    SOCKET sListen = BindServerOverlapped(PORT);
    printf("Listening on port %d...\n", PORT);

    while (1) {
        SOCKET sClient = accept(sListen, 0, 0);
        printf("Socket %d connected\n", (int)sClient);

        LPPER_HANDLE_DATA PerHandleData =
            (LPPER_HANDLE_DATA)calloc(1, sizeof(PER_HANDLE_DATA));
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

        LPPER_IO_OPERATION_DATA PerIoData =
            (LPPER_IO_OPERATION_DATA)calloc(1, sizeof(PER_IO_OPERATION_DATA));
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