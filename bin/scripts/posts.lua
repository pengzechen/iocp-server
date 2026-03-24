-- posts.lua — 博客文章数据，通过 require("posts") 加载
POSTS = {
    {
        id = 1,
        title = "从零构建 IOCP HTTP 服务器",
        tag = "架构设计",
        date = "2026-03-01",
        read_time = "8 分钟",
        author = "IOCP 开发者",
        excerpt = "深入探讨 Windows I/O 完成端口的工作原理，以及如何在 C 语言中构建一个高性能异步 HTTP 服务器框架。",
        body = [[
<h2>什么是 IOCP？</h2>
<p>I/O Completion Port（IOCP）是 Windows 提供的高性能异步 I/O 机制，专为大量并发连接设计。与 select/epoll 的事件通知模型不同，IOCP 直接将 I/O 完成结果投递到线程池，减少了系统调用次数。</p>
<h2>核心数据结构</h2>
<p>每个连接对应一个 <code>PER_HANDLE_DATA</code> 结构，绑定了 SOCKET 和读写缓冲区。线程池中的 worker 调用 <code>GetQueuedCompletionStatus</code> 阻塞等待，有事件时立即处理。</p>
<pre><code>// 创建完成端口
HANDLE iocp = CreateIoCompletionPort(
    INVALID_HANDLE_VALUE, NULL, 0, num_threads);

// 绑定新连接
CreateIoCompletionPort(
    (HANDLE)client_sock, iocp, (ULONG_PTR)ctx, 0);</code></pre>
<h2>线程模型</h2>
<p>这种模型下线程数与连接数完全解耦——16 个 worker 线程可轻松处理数万并发连接，CPU 利用率远优于每连接一线程的模式。</p>
<h2>性能特点</h2>
<ul>
<li>无锁的 I/O 分发（内核级完成队列）</li>
<li>零拷贝 AcceptEx 预投递</li>
<li>TLS 握手与数据读写异步解耦</li>
</ul>
<blockquote>IOCP 是 Windows 平台 C10K 问题的标准解法，Node.js、libuv 在 Windows 上底层均使用 IOCP。</blockquote>
]]
    },
    {
        id = 2,
        title = "Lua 脚本引擎：每线程独立 VM 设计",
        tag = "Lua 集成",
        date = "2026-03-08",
        read_time = "6 分钟",
        author = "IOCP 开发者",
        excerpt = "从全局单 lua_State + 互斥锁到每线程独立 VM（TLS）的演进过程，以及零锁并发带来的性能提升。",
        body = [[
<h2>初版：全局 lua_State + CRITICAL_SECTION</h2>
<p>最初实现使用一个全局 <code>lua_State</code> 加 <code>CRITICAL_SECTION</code> 保护，所有线程串行执行 Lua 代码。这在低并发下工作良好，但在 IOCP 多线程场景下，锁竞争会成为瓶颈。</p>
<h2>问题分析</h2>
<p>IOCP 默认开启 CPU 核数 × 2 的 worker 线程。如果每个请求都要经过全局 Lua 锁，即使每次 Lua 调用仅需 0.1ms，16 线程的理论并发也只有 10000 req/s，与 C 路由的 100000+ 相差 10 倍。</p>
<h2>解决方案：TLS 每线程 VM</h2>
<p>使用 Windows TLS（Thread Local Storage）为每个 worker 线程按需创建独立的 <code>lua_State</code>：</p>
<pre><code>static DWORD g_tls_index;

static lua_State *lua_engine_get(void) {
    lua_State *L = TlsGetValue(g_tls_index);
    if (!L) {
        L = create_lua_state();   // 首次调用时创建
        TlsSetValue(g_tls_index, L);
    }
    return L;
}</code></pre>
<h2>内存代价</h2>
<p>每个 <code>lua_State</code> 空载约 200KB，16 个线程共 3.2MB，完全可以接受。</p>
<h3>注意事项</h3>
<ul>
<li>线程间不能共享 Lua 全局变量（每个 VM 独立）</li>
<li>in-memory 状态（如计数器）需放到 C 层用原子操作维护</li>
<li>脚本每次启动时加载一次，修改后需重启服务器</li>
</ul>
]]
    },
    {
        id = 3,
        title = "TLS 集成：OpenSSL 与 IOCP 的结合",
        tag = "网络安全",
        date = "2026-03-12",
        read_time = "7 分钟",
        author = "IOCP 开发者",
        excerpt = "在 IOCP 异步 I/O 模型下正确集成 OpenSSL，处理非阻塞 BIO、握手重试和证书自签名配置。",
        body = [[
<h2>挑战：OpenSSL 与异步 I/O 的阻抗</h2>
<p>OpenSSL 原生为阻塞 socket 设计。在 IOCP 中，socket 处于异步模式，需要使用 Memory BIO 手动管理加解密数据流。</p>
<h2>Memory BIO 模型</h2>
<p>每个 TLS 连接维护两个 BIO：</p>
<pre><code>BIO *rbio = BIO_new(BIO_s_mem());  // 网络数据 → OpenSSL
BIO *wbio = BIO_new(BIO_s_mem());  // OpenSSL → 网络
SSL_set_bio(ssl, rbio, wbio);</code></pre>
<p>收到网络数据后写入 <code>rbio</code>，然后调用 <code>SSL_read</code>；要发送时调用 <code>SSL_write</code>，再从 <code>wbio</code> 读出加密字节。</p>
<h2>握手状态机</h2>
<p>TLS 握手可能需要多次往返，每次 <code>SSL_do_handshake</code> 返回 <code>SSL_ERROR_WANT_READ</code> 时，需要等待更多数据抵达后重试。这与 IOCP 的事件驱动模型天然吻合。</p>
<h2>证书配置</h2>
<p>使用 mkcert 生成本地可信证书，避免每次打开页面都有安全警告：</p>
<pre><code>mkcert -install
mkcert localhost 127.0.0.1</code></pre>
<blockquote>生产环境应使用 Let's Encrypt 或商业 CA 签发的证书。</blockquote>
]]
    },
    {
        id = 4,
        title = "Robin Hood Hashmap 实现详解",
        tag = "数据结构",
        date = "2026-03-15",
        read_time = "5 分钟",
        author = "IOCP 开发者",
        excerpt = "开放寻址哈希表中 Robin Hood 探测策略的核心思想、插入/查找/删除实现，以及与链表法的性能对比。",
        body = [[
<h2>为什么选择 Robin Hood？</h2>
<p>HTTP 请求包含大量 header 键值对（通常 10~30 个），需要一个高效、内存友好的容器。Robin Hood Hashing 是开放寻址哈希表的变种，通过"劫贫济富"策略降低查找的方差。</p>
<h2>核心思想</h2>
<p>每个 slot 记录 <strong>probe distance</strong>（当前 key 距离其理想位置的距离）。插入时若当前 key 的 probe distance 小于已占用 slot 的值，则"抢夺"该 slot，被抢的 key 继续向后探测。</p>
<pre><code>// 插入时的 Robin Hood 交换
if (slot_dist < entry->dist) {
    SWAP(key,   entry->key);
    SWAP(value, entry->value);
    SWAP(dist,  entry->dist);
}</code></pre>
<h2>查找优化</h2>
<p>查找时，如果当前 slot 的 probe distance 大于目标 key 的预期距离，可以提前退出，复杂度接近 O(1)。</p>
<h2>性能数据</h2>
<table>
<thead><tr><th>操作</th><th>链表法</th><th>Robin Hood</th></tr></thead>
<tbody>
<tr><td>查找（命中）</td><td>O(1+α)</td><td>O(1) 均摊</td></tr>
<tr><td>内存局部性</td><td>差</td><td>极好（连续内存）</td></tr>
<tr><td>负载因子 0.9</td><td>稳定</td><td>仍高效</td></tr>
</tbody>
</table>
]]
    },
    {
        id = 5,
        title = "HTTP 请求解析：multipart 与 chunked",
        tag = "协议实现",
        date = "2026-03-18",
        read_time = "6 分钟",
        author = "IOCP 开发者",
        excerpt = "手写 HTTP/1.1 请求解析器的踩坑记录，包含 partial read 处理、multipart/form-data 边界解析和 chunked 传输。",
        body = [[
<h2>HTTP 解析的难点</h2>
<p>HTTP/1.1 看起来简单，实际上有很多边缘情况：数据可能分多个 TCP 包到达（partial read），Content-Length 可能超过单次缓冲区大小，multipart 边界可能跨越缓冲区边界……</p>
<h2>Partial Read 处理</h2>
<p>IOCP 每次 <code>GetQueuedCompletionStatus</code> 只保证收到了 <strong>至少 1 字节</strong>。正确做法是维护一个 per-connection 的累积缓冲区，每次数据到达后重新尝试解析：</p>
<pre><code>// 累积到完整 header 为止
if (strstr(buf, "\r\n\r\n") == NULL) {
    // 继续投递 ReadFile，等待更多数据
    post_read(ctx);
    return;
}</code></pre>
<h2>multipart/form-data</h2>
<p>文件上传使用 multipart 格式，每个 part 以 <code>--boundary</code> 分隔。解析器需要：</p>
<ul>
<li>从 Content-Type header 提取 boundary 字符串</li>
<li>扫描 body 找到所有 <code>--boundary\r\n</code> 和 <code>--boundary--</code></li>
<li>解析每个 part 的子 header（Content-Disposition, Content-Type）</li>
</ul>
<h2>已知 Bug 回顾</h2>
<p>开发过程中遇到的典型 bug：boundary 末尾 <code>\r\n</code> 未去除导致 strcmp 失败；query string 中 <code>=</code> 出现在 value 部分时解析截断；multipart body 含二进制数据时 strlen 提前终止。</p>
<blockquote>手写解析器最大的价值不是性能，而是对协议的深度理解。</blockquote>
]]
    },
    {
        id = 6,
        title = "压测实战：C vs Lua 路由性能分析",
        tag = "性能优化",
        date = "2026-03-22",
        read_time = "5 分钟",
        author = "IOCP 开发者",
        excerpt = "使用自制 Python 压测脚本对比 C 纯字符串返回、C View、Lua View 三种模式的 QPS 和延迟分布。",
        body = [[
<h2>测试方法</h2>
<p>使用 bench_compare.py，128 并发，每端点 5000 请求，全部走 HTTP（绕过 TLS 开销），在本机 loopback 接口测试。</p>
<h2>测试端点</h2>
<table>
<thead><tr><th>端点</th><th>类型</th><th>说明</th></tr></thead>
<tbody>
<tr><td>/json</td><td>C 纯字符串</td><td>直接返回静态 JSON 字符串，最小开销</td></tr>
<tr><td>/hello</td><td>C View</td><td>query 参数解析 + snprintf 构建 HTML</td></tr>
<tr><td>/lua/json</td><td>Lua View</td><td>Lua 函数返回 JSON table</td></tr>
<tr><td>/lua/hello</td><td>Lua View</td><td>Lua query 解析 + 字符串拼接</td></tr>
</tbody>
</table>
<h2>结果分析</h2>
<p>在 TLS 每线程 VM 模式下，Lua 路由的 QPS 约为 C 路由的 <strong>80%~90%</strong>，主要开销来自：</p>
<ul>
<li>C → Lua 调用栈切换（push_request_table 构造 Lua table）</li>
<li>Lua 字符串拼接的 GC 压力</li>
<li>lua_result_to_response 的 res_build 调用</li>
</ul>
<h2>优化方向</h2>
<p>如果需要进一步缩小差距，可以：减少 push_request_table 复制的字段数量（按需传递）；对高频路由使用 C 路由而非 Lua；或在 Lua 中缓存静态响应字符串避免每次拼接。</p>
<blockquote>对于大多数 Web 场景，80% 的 C 性能 + 100% 的 Lua 灵活性是非常划算的选择。</blockquote>
]]
    },
}

return POSTS