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
    {
        id = 7,
        title = "服务器全貌：架构、特性与使用指南",
        tag = "项目总览",
        date = "2026-03-26",
        read_time = "12 分钟",
        author = "IOCP 开发者",
        excerpt = "一篇综合介绍文章，覆盖 IOCP 网络层、路由系统、Lua 脚本引擎、静态文件、WebSocket、Session、配置系统等所有模块的设计与使用方法。",
        body = [[
<h2>项目简介</h2>
<p>这是一个基于 <strong>Windows IOCP（I/O Completion Ports）</strong> 的高性能 HTTP/WebSocket 服务器，使用 C99 编写，内嵌 Lua 5.5 作为脚本引擎。整个项目从底层 socket 到 Lua API 均手工实现，无第三方 Web 框架依赖。</p>

<h2>一、IOCP 网络层</h2>
<p>网络核心基于 Windows IOCP 完成端口，配合 AcceptEx 预投递连接池实现真正的零拷贝异步接受。</p>
<ul>
<li><strong>AcceptEx 预投递池</strong>：默认预投递 16 个接受操作（最大 32），新连接到达时无需额外系统调用</li>
<li><strong>工作线程</strong>：默认 CPU 核数 × 2，可通过配置文件调整</li>
<li><strong>连接池</strong>：4096 个 <code>conn_t</code> 预分配，侵入式链表管理，O(1) 分配与回收</li>
<li><strong>IPv6 双栈</strong>：单端口同时监听 IPv4 和 IPv6（IPv4-mapped）</li>
<li><strong>大 body 分包接收</strong>：超大请求体分多次 IOCP 事件递增接收，超限返回 <code>413</code> 并 drain 数据</li>
</ul>
<pre><code>// 工作线程循环
DWORD bytes; ULONG_PTR key; OVERLAPPED *ov;
GetQueuedCompletionStatus(iocp, &amp;bytes, &amp;key, &amp;ov, INFINITE);</code></pre>

<h2>二、路由系统</h2>
<p>路由同时支持 C 层注册和 Lua 层注册，三种匹配模式：</p>
<table>
<thead><tr><th>类型</th><th>机制</th><th>示例</th></tr></thead>
<tbody>
<tr><td>精确路由</td><td>hashmap O(1)</td><td><code>GET /api/users</code></td></tr>
<tr><td>参数路由</td><td>模式数组顺序匹配</td><td><code>/users/:id</code></td></tr>
<tr><td>通配符路由</td><td>前缀匹配</td><td><code>/files/*path</code></td></tr>
</tbody>
</table>
<p>Lua API 示例：</p>
<pre><code>-- 路径参数路由
server.route("GET", "/users/:id", function(req)
    local user_id = req.route_params["id"]
    return { status = 200, body = "User: " .. user_id }
end)

-- 通配符路由
server.route("GET", "/files/*path", function(req)
    return { status = 200, body = "File: " .. req.route_params["path"] }
end)</code></pre>

<h2>三、中间件系统</h2>
<p>支持前置（before）和后置（after）两种中间件，可在 C 层或 Lua 层注册：</p>
<pre><code>-- 前置：认证检查
server.use(function(req)
    if req.path:match("^/admin") and not req.headers["Authorization"] then
        return { status = 401, body = "Unauthorized" }
    end
    return "next"  -- 继续下一个处理器
end)

-- 后置：注入 CORS 头
server.use_after(function(req, res)
    res.headers["Access-Control-Allow-Origin"] = "*"
end)</code></pre>
<p>前置中间件返回 <code>"next"</code> 表示放行，返回响应对象则短路（直接响应客户端）。</p>

<h2>四、Lua 脚本引擎</h2>
<p>每个 IOCP 工作线程拥有独立的 <code>lua_State</code>，通过 Windows TLS（Thread Local Storage）管理，实现完全无锁的并发执行。</p>
<ul>
<li><strong>Per-thread VM</strong>：16 个线程各自一个 VM，无任何 Lua 层锁竞争</li>
<li><strong>热重载</strong>：运行时输入 <code>reload</code> 命令即可重载所有 Lua 脚本，不中断活跃连接</li>
<li><strong>自动加载</strong>：启动时扫描 <code>scripts_dir</code> 下所有 <code>.lua</code> 文件</li>
</ul>
<p>Lua 路由处理函数中可用的 <code>req</code> 对象字段：</p>
<pre><code>req.method          -- "GET" / "POST" / ...
req.path            -- "/api/users"
req.query["key"]    -- 查询字符串参数
req.headers["key"]  -- HTTP 请求头
req.route_params["key"]  -- 路由捕获参数
req.body            -- 请求体字符串</code></pre>
<p>响应格式（返回 Lua table）：</p>
<pre><code>return {
    status       = 200,
    content_type = "application/json; charset=utf-8",
    body         = json_encode(data),
}</code></pre>

<h2>五、静态文件服务</h2>
<p>将 <code>www_root</code> 目录下的文件通过 HTTP 直接暴露，具备生产级缓存机制：</p>
<ul>
<li><strong>内存缓存</strong>：小于 2MB 的文件全量缓存，大文件流式发送</li>
<li><strong>ETag + 304</strong>：自动 HTTP 协商缓存，避免重复传输</li>
<li><strong>gzip 双副本</strong>：文本类型文件同时缓存原始和 gzip 压缩版本</li>
<li><strong>后台扫描线程</strong>：定期扫描文件变更（默认每 10 秒），自动更新缓存</li>
<li><strong>SRWLOCK</strong>：读写锁保护缓存哈希表，读操作完全无锁竞争</li>
<li><strong>28 种 MIME 类型</strong>：内置 .html/.css/.js/.json/.png/.svg 等常用类型映射</li>
</ul>

<h2>六、WebSocket 支持</h2>
<p>内置 WebSocket 实现（SHA-1 + Base64 自实现，无 OpenSSL 依赖），支持文本/二进制帧：</p>
<pre><code>-- Lua 注册 WebSocket 路由
server.ws("/chat/:room", function(msg)
    return "echo: " .. msg
end)</code></pre>
<p>支持 TEXT、BINARY、PING/PONG、CLOSE 帧的完整处理。</p>

<h2>七、Session 系统</h2>
<p>内存 hashmap + <code>CRITICAL_SECTION</code> 实现的轻量 Session：</p>
<ul>
<li>Session ID：10 字符随机字符串（a-zA-Z0-9），存于 Cookie <code>dmfsession</code></li>
<li>默认过期时间 300 秒</li>
<li>API：<code>session_create</code>、<code>session_get_r</code>、<code>session_set_r</code>、<code>session_destroy</code></li>
</ul>

<h2>八、日志系统</h2>
<p>异步生产者-消费者模型，<code>log_write()</code> 仅入队，后台专用线程负责写文件，不阻塞工作线程：</p>
<pre><code>// 4 个级别：info=0, debug=1, warn=2, error=3
LOG_INFO("server started on port %d", g_cfg.port);
LOG_ERROR("connection pool exhausted");</code></pre>
<ul>
<li>文件大小轮转（默认 10MB）</li>
<li>启动前通过 <code>log_configure(file, level)</code> 配置路径和最低级别</li>
</ul>

<h2>九、Gzip 压缩</h2>
<p>动态响应和静态文件均支持 gzip 压缩，压缩条件：</p>
<ul>
<li>客户端发送 <code>Accept-Encoding: gzip</code></li>
<li>原始内容大于 1KB</li>
<li>MIME 类型为文本类（text/*、application/json、application/javascript 等）</li>
<li>压缩后体积确实更小</li>
</ul>

<h2>十、优雅关机</h2>
<p>两阶段关机策略：</p>
<ul>
<li><strong>第 1 次 Ctrl+C</strong>：停止接受新连接，等待活跃连接自然结束（最长 <code>drain_timeout_sec</code>，默认 30 秒）</li>
<li><strong>第 2 次 Ctrl+C</strong>：立即强制退出（<code>ExitProcess(0)</code>）</li>
</ul>

<h2>十一、运行时控制台命令</h2>
<p>服务器运行时可直接在终端输入命令：</p>
<table>
<thead><tr><th>命令</th><th>功能</th></tr></thead>
<tbody>
<tr><td><code>reload</code></td><td>热重载所有 Lua 脚本（不中断活跃连接）</td></tr>
<tr><td><code>status</code></td><td>显示当前活跃连接数</td></tr>
<tr><td><code>quit</code></td><td>触发优雅关机</td></tr>
<tr><td><code>help</code></td><td>显示命令帮助</td></tr>
</tbody>
</table>

<h2>十二、配置系统（config.lua）</h2>
<p>使用 Lua 脚本作为配置文件，启动时传入路径，未传入则在可执行文件同目录自动生成默认 <code>config.lua</code>：</p>
<pre><code>server2.exe                    -- 自动使用 ./config.lua
server2.exe /path/config.lua   -- 指定配置文件</code></pre>
<p>配置文件结构：</p>
<pre><code>server = {
    port             = 8080,
    iocp_threads     = 0,        -- 0 = CPU核数×2
    conn_pool_size   = 4096,
    accept_pool_size = 16,
    max_body_size    = 16 * 1024 * 1024,
    drain_timeout    = 30,
    www_root         = "./www",
    scripts_dir      = "./scripts",
}

log = {
    file    = "server.log",
    level   = "info",    -- info / debug / warn / error
    max_mb  = 10,
}

static = {
    scan_interval = 10,  -- 后台扫描间隔（秒）
    cache_mb      = 50,  -- 静态文件缓存内存上限（MB）
}</code></pre>

<h2>并发设计总结</h2>
<table>
<thead><tr><th>模块</th><th>并发策略</th><th>特性</th></tr></thead>
<tbody>
<tr><td>网络 I/O</td><td>IOCP 完成端口</td><td>内核级无锁分发</td></tr>
<tr><td>连接池</td><td>自旋临界区</td><td>O(1) 分配</td></tr>
<tr><td>路由 / 中间件</td><td>只读，无锁</td><td>注册后不变</td></tr>
<tr><td>Lua VM</td><td>Per-thread TLS</td><td>完全无锁</td></tr>
<tr><td>静态文件缓存</td><td>SRWLOCK</td><td>读多写少</td></tr>
<tr><td>Session</td><td>CRITICAL_SECTION</td><td>细粒度保护</td></tr>
<tr><td>日志</td><td>生产者-消费者队列</td><td>零阻塞写入</td></tr>
</tbody>
</table>
<blockquote>无全局锁竞争瓶颈，同一台机器上可轻松支持数万并发连接。</blockquote>
]]
    },
    {
        id = 8,
        title = "异步数据库查询：SQLite + IOCP 线程池集成",
        tag = "数据库",
        date = "2026-04-01",
        read_time = "10 分钟",
        author = "IOCP 开发者",
        excerpt = "在 IOCP HTTP 服务器中集成异步数据库查询，使用 QueueUserWorkItem 线程池执行阻塞 SQL，PostQueuedCompletionStatus 回投 IOCP 实现零竞态回调。",
        body = [[
<h2>为什么需要异步 DB 查询？</h2>
<p>IOCP 工作线程是整个服务器的命脉——它们循环调用 <code>GetQueuedCompletionStatus</code>，处理网络读写、连接接受和响应发送。如果在 IOCP 线程中直接执行 SQL 查询（哪怕只需要 5ms），当并发连接较多时，所有工作线程都可能阻塞在数据库上，导致整个服务器停止响应网络事件。</p>
<p>解决思路很简单：<strong>把阻塞操作扔到专用线程池，完成后通知 IOCP</strong>。</p>

<h2>架构概览</h2>
<pre><code>IOCP 工作线程 (CPU×2)              Windows 系统线程池
      │                                   │
      │  收到 HTTP 请求                     │
      │── QueueUserWorkItem ──────────────→│
      │  立即返回 DB_PENDING                │  阻塞执行 sqlite3_step()
      │  继续处理其他连接                    │
      │                                   │  SQL 完成
      │←── PostQueuedCompletionStatus ────│
      │  IOCP 取出 DB 完成事件              │
      │  查 conn_map 验证连接存活           │
      │  调用回调函数发送响应               │</code></pre>
<p>整条链路中，IOCP 工作线程从未阻塞在 SQL 上。</p>

<h2>核心问题：连接可能已断开</h2>
<p>DB 查询在线程池中执行时需要几毫秒到几十毫秒。在这段时间里，客户端可能断开连接，<code>close_client()</code> 已经释放了 <code>PER_HANDLE_DATA</code> 并归还到对象池（甚至被新连接复用）。如果 DB 回调仍持有旧的 <code>phd</code> 指针，就会产生 <strong>use-after-free</strong>。</p>

<h3>解决方案：conn_id 弱引用</h3>
<p>每个连接分配时获取一个单调递增的 <code>conn_id</code>（原子操作生成），同时注册到全局的 <code>conn_map</code>（hashmap: conn_id → phd*）。DB 工作项只携带 <code>conn_id</code>，不持有指针：</p>
<pre><code>// handle_alloc() 中
phd->conn_id = db_conn_id_next();          // 原子自增
db_conn_map_register(phd->conn_id, phd);   // 注册到映射表

// close_client() 中 —— 必须先移除再释放！
db_conn_map_unregister(phd->conn_id);      // 移除映射
closesocket(phd->Socket);                  // 释放资源
handle_free(phd);</code></pre>
<p>DB 回调在 IOCP 线程中执行时，先查表：</p>
<pre><code>void *phd = db_conn_map_lookup(done->conn_id);
if (phd == NULL) {
    // 连接已断开，丢弃结果，释放内存
    db_result_free(&done->result);
    free(done);
    return;
}
// 连接存活，发送响应
done->callback(phd, done->after_write, &done->result, done->user_data);</code></pre>

<h2>为什么绑定 IOCP 而不是直接在 DB 线程发响应？</h2>
<p>如果 DB 线程直接调用 <code>start_async_write()</code>，就和 IOCP 工作线程形成了并发竞争——两个线程同时操作同一个 <code>phd</code> 的字段（<code>after_write</code>、<code>write_ion</code>、socket 关闭标志等），需要给每个连接加细粒度锁，代码复杂度急剧上升。</p>
<p>通过 <code>PostQueuedCompletionStatus</code>，DB 完成事件和网络 I/O 完成事件一样排进 IOCP 队列，由工作线程串行取出处理。同一连接的所有操作（读完成、写完成、DB 完成、关闭）在同一个模型下调度，<strong>天然无竞态</strong>。</p>
<blockquote>PostQueuedCompletionStatus 的开销极小（往内核队列塞一个完成包），换来的是整个连接生命周期操作的序列化——这正是 IOCP 的设计哲学。</blockquote>

<h2>DB 模块 API</h2>
<p>对外接口定义在 <code>db.h</code>，核心 API：</p>
<table>
<thead><tr><th>函数</th><th>说明</th></tr></thead>
<tbody>
<tr><td><code>db_init()</code></td><td>打开 SQLite（WAL 模式 + FK），初始化 conn_map 和临界区</td></tr>
<tr><td><code>db_shutdown()</code></td><td>关闭数据库，释放映射表和临界区</td></tr>
<tr><td><code>db_async_query()</code></td><td>提交异步 SQL（无参数），立即返回</td></tr>
<tr><td><code>db_async_query_params()</code></td><td>提交异步参数化 SQL（防注入），立即返回</td></tr>
<tr><td><code>db_sync_query()</code></td><td>同步执行有结果集的 SQL（建表等初始化场景）</td></tr>
<tr><td><code>db_sync_exec()</code></td><td>同步执行无结果集的 SQL</td></tr>
</tbody>
</table>

<h3>异步查询流程代码</h3>
<pre><code>// view 函数中提交异步查询
res_buf_t view_db_users(const request_t *req)
{
    db_async_query(req->conn_id, req->after_write,
                   "SELECT id, name, email FROM users",
                   on_users_query_done, NULL);
    return RES_DB_PENDING;   // 哨兵值，告诉框架"响应稍后发送"
}

// 回调：在 IOCP 线程中执行
static void on_users_query_done(db_conn_handle_t conn,
                                int after_write,
                                db_result_t *result,
                                void *user_data)
{
    // 构建 JSON 响应
    char body[8192];
    // ... 遍历 result->rows 构建 JSON ...
    
    // 发送响应
    db_send_response(conn, after_write, buf.data, buf.size);
}</code></pre>

<h2>RES_DB_PENDING 哨兵值</h2>
<p>view 函数返回 <code>RES_DB_PENDING</code>（一个特殊的 <code>res_buf_t</code>）信号给 <code>dispatch_http</code>：这个请求的响应尚未就绪，不要发送也不要关闭连接。等 DB 回调触发后，框架会负责发送真正的响应。</p>
<pre><code>#define RES_DB_PENDING  ((res_buf_t){ (char *)(uintptr_t)1, 0 })

// dispatch_http 中检测
res_buf_t buf = view_handler(req);
if (buf.data == (char*)(uintptr_t)1 && buf.size == 0) {
    // DB 异步操作进行中，不发送响应
    return;
}</code></pre>

<h2>参数化查询防注入</h2>
<p>直接拼接用户输入到 SQL 是经典的注入漏洞。框架提供 <code>db_async_query_params()</code>，通过 <code>sqlite3_bind_text</code> 绑定参数：</p>
<pre><code>// 安全：参数化查询
const char *params[] = { name, email };
db_async_query_params(conn_id, after_write,
    "INSERT INTO users (name, email) VALUES (?, ?)",
    params, 2, on_insert_done, NULL);

// 危险：字符串拼接（绝对不要这样做！）
// snprintf(sql, sizeof(sql),
//     "INSERT INTO users (name) VALUES ('%s')", name);</code></pre>
<p>框架内部会深拷贝 SQL 和参数数组，提交到线程池后在临界区中执行 <code>sqlite3_bind_text</code>，SQLITE_STATIC 安全，因为参数生命周期覆盖了整个 step 过程。</p>

<h2>线程安全设计</h2>
<p>SQLite 的同一个 <code>sqlite3*</code> 连接不是线程安全的（即使开启了 SQLITE_THREADSAFE）。本框架使用<strong>单连接 + CRITICAL_SECTION</strong> 保护：</p>
<pre><code>static CRITICAL_SECTION g_db_cs;

static DWORD WINAPI db_work_callback(LPVOID ctx) {
    db_work_item_t *item = (db_work_item_t *)ctx;
    
    EnterCriticalSection(&g_db_cs);      // 串行化 SQL 执行
    db_result_t result = sqlite_exec_query(item->sql);
    LeaveCriticalSection(&g_db_cs);
    
    // 构建完成上下文，投递 IOCP
    PostQueuedCompletionStatus(g_hCompPort, 0,
        DB_COMPLETION_KEY, (LPOVERLAPPED)done);
    return 0;
}</code></pre>
<p>WAL 模式下读操作可以并发（读不阻塞写），但写操作仍需串行。对于大多数 Web 场景，单连接 + CS 足够；如果写入并发极高，可扩展为连接池。</p>

<h2>32 位 MinGW 适配</h2>
<p>项目使用 MinGW 32-bit（GCC 9.2）编译，踩了两个坑：</p>
<ul>
<li><strong>Thread Pool API 不可用</strong>：MinGW32 的头文件没有 <code>PTP_POOL</code>、<code>TP_CALLBACK_ENVIRON</code> 等类型定义。改用 <code>QueueUserWorkItem</code>（Win2K 即可用），使用系统默认线程池</li>
<li><strong>InterlockedIncrement64 不可用</strong>：32 位系统无原生 64 位原子操作。将 conn_id 类型从 <code>uint64_t</code> 降为 <code>ULONG</code>（32 位），使用 <code>InterlockedIncrement</code></li>
</ul>

<h2>可扩展性</h2>
<p>当前实现使用 SQLite 作为后端，但架构预留了扩展点：</p>
<ul>
<li><code>db_work_callback</code> 中的执行逻辑可替换为 MySQL C API（<code>mysql_real_query</code>）或 Redis（<code>redisCommand</code>）</li>
<li>查询结果使用通用的 <code>db_result_t</code>（行/列/错误消息），与后端无关</li>
<li>配置文件中的 <code>[database]</code> 分组已预留 <code>pool_min</code> / <code>pool_max</code> 参数，可用于真正的连接池</li>
</ul>

<h2>总结</h2>
<table>
<thead><tr><th>设计决策</th><th>方案</th><th>理由</th></tr></thead>
<tbody>
<tr><td>SQL 执行位置</td><td>QueueUserWorkItem 线程池</td><td>不阻塞 IOCP 工作线程</td></tr>
<tr><td>结果通知方式</td><td>PostQueuedCompletionStatus</td><td>序列化连接操作，天然无竞态</td></tr>
<tr><td>连接生命周期</td><td>conn_id + hashmap 弱引用</td><td>安全处理连接已断开场景</td></tr>
<tr><td>SQL 安全</td><td>sqlite3_bind_text 参数化</td><td>防止 SQL 注入</td></tr>
<tr><td>SQLite 线程安全</td><td>单连接 + CRITICAL_SECTION</td><td>简单可靠，WAL 模式下够用</td></tr>
</tbody>
</table>
<blockquote>异步不等于非阻塞——底层 SQL 仍是阻塞调用，但通过线程池 + IOCP 通知的组合，IOCP 工作线程始终保持非阻塞，这是 Windows 平台异步 I/O 的标准模式。</blockquote>
]]
    },
    {
        id = 9,
        title = "Lua 脚本异步数据库：db.* API 设计与实现",
        tag = "Lua",
        date = "2026-04-03",
        read_time = "8 分钟",
        author = "IOCP 开发者",
        excerpt = "将 C 层异步数据库框架暴露给 Lua 脚本，通过全局函数名回调机制兼容 per-thread VM 架构，实现 Lua 路由中的非阻塞 SQL 查询。",
        body = [[
<h2>背景</h2>
<p>上一篇文章实现了 C 层的异步数据库框架（SQLite + QueueUserWorkItem + PostQueuedCompletionStatus）。C 侧的 view 函数可以调用 <code>db_async_query()</code> 提交工作项并返回 <code>RES_DB_PENDING</code> 哨兵值，由 IOCP 在 DB 完成后回调发送响应。</p>
<p>但项目的 Lua 脚本引擎同样需要数据库能力——博客 API、用户管理等业务逻辑都在 Lua 中编写。本文介绍如何把异步 DB 框架桥接到 Lua 侧，设计了 <code>db.*</code> 全局 API。</p>

<h2>核心挑战：per-thread Lua VM</h2>
<p>本项目的 Lua 引擎采用 <strong>per-thread VM</strong> 架构——每个 IOCP 工作线程通过 TLS 拥有独立的 <code>lua_State</code>，所有 VM 加载相同的脚本文件。这意味着：</p>
<ul>
<li>Lua 中的函数引用（registry index）是 <strong>VM 局部的</strong>，不能跨线程传递</li>
<li>接收 HTTP 请求的线程 A，和 DB 完成后处理 IOCP 事件的线程 B，运行的是<strong>不同的 lua_State</strong></li>
<li>传统的"存回调函数引用"方式完全行不通</li>
</ul>

<h3>解决方案：全局函数名字符串</h3>
<p>既然每个 VM 加载相同脚本，全局函数在所有 VM 中都存在且同名。我们用<strong>函数名字符串</strong>标识回调：</p>
<pre><code>-- Lua 路由中
db.async_query(req, "SELECT * FROM users", "on_users_done")
return "db_pending"

-- 全局回调函数（所有 VM 中都有）
function on_users_done(result)
    return { status = 200, content_type = "application/json",
             body = json_encode(result.rows) }
end</code></pre>
<p>DB 完成后，IOCP 线程（可能是任意工作线程）取出该线程自己的 <code>lua_State</code>，通过 <code>lua_getglobal(L, "on_users_done")</code> 找到函数并调用。因为脚本一致，函数必然存在。</p>

<h2>db.* API 一览</h2>
<table>
<thead><tr><th>函数</th><th>说明</th><th>返回</th></tr></thead>
<tbody>
<tr><td><code>db.exec(sql)</code></td><td>同步执行无结果集 SQL（建表等）</td><td>ok, errmsg</td></tr>
<tr><td><code>db.query(sql)</code></td><td>同步查询，返回结果表</td><td>result_table</td></tr>
<tr><td><code>db.async_query(req, sql, cb)</code></td><td>异步查询，cb 为全局函数名</td><td>无（Lua 端返回 "db_pending"）</td></tr>
<tr><td><code>db.async_query_params(req, sql, params, cb)</code></td><td>异步参数化查询（防注入）</td><td>无（同上）</td></tr>
</tbody>
</table>
<p>同步 API 适合初始化场景（建表、schema 迁移），异步 API 用于正常请求处理。</p>

<h2>数据流：从请求到响应</h2>
<pre><code>1. HTTP 请求到达 IOCP 工作线程 A
2. lua_route_dispatch() 匹配路由，调用 Lua handler
3. handler 调用 db.async_query(req, sql, "on_done")
   └── C 侧：提取 req.conn_id + after_write，创建 async_ctx（含回调名）
   └── 调用 db_async_query()，提交到系统线程池
4. handler 返回 "db_pending"（字符串）
5. lua_route_dispatch() 检测到 "db_pending"，返回 RES_DB_PENDING 哨兵
6. dispatch_http() 检测哨兵，设置 db_pending = 1，不发送响应

--- DB 线程池执行 SQL ---

7. SQL 完成，PostQueuedCompletionStatus 投递 DB_COMPLETION_KEY
8. IOCP 工作线程 B 取出完成事件
9. conn_map 查表验证连接存活
10. lua_db_on_complete():
    └── 获取线程 B 的 lua_State
    └── lua_getglobal(L, "on_done") 查找回调
    └── push_db_result() 将 C 结果转 Lua 表
    └── pcall 调用回调，获取 response 表
    └── 构建 HTTP 响应，调用 db_send_response() 发送</code></pre>

<h2>result 表结构</h2>
<p>回调函数接收的 <code>result</code> 表统一格式：</p>
<pre><code>{
    ok       = true,          -- 查询是否成功
    errmsg   = nil,           -- 错误消息（ok=false 时）
    affected = 0,             -- 受影响行数（INSERT/UPDATE/DELETE）
    rows = {                  -- 结果行数组
        { id = "1", name = "Alice", email = "alice@test.com" },
        { id = "2", name = "Bob",   email = "bob@test.com" },
    }
}</code></pre>
<p>注意：SQLite 返回的所有值都是字符串（或 NULL 转为空字符串），数字需要 Lua 侧 <code>tonumber()</code> 转换。</p>

<h2>完整使用示例</h2>
<pre><code>-- 辅助函数
local function json_ok(data)
    data.status = "ok"
    return { status = 200, content_type = "application/json; charset=utf-8",
             body = json_encode(data) }
end

local function json_err(result)
    return { status = 500, content_type = "application/json; charset=utf-8",
             body = json_encode({ status="error", message=result.errmsg }) }
end

-- 全局回调
function on_users_done(result)
    if not result.ok then return json_err(result) end
    return json_ok({ count = #result.rows, rows = result.rows })
end

function on_insert_done(result)
    if not result.ok then return json_err(result) end
    return json_ok({ affected = result.affected })
end

-- 路由：异步查询用户列表
server.route("GET", "/lua/db/users", function(req)
    db.async_query(req,
        "SELECT id, name, email FROM users ORDER BY id DESC",
        "on_users_done")
    return "db_pending"
end)

-- 路由：异步参数化插入
server.route("GET", "/lua/db/insert", function(req)
    local name  = req.query["name"]  or "anonymous"
    local email = req.query["email"] or ""
    db.async_query_params(req,
        "INSERT INTO users (name, email) VALUES (?, ?)",
        { name, email }, "on_insert_done")
    return "db_pending"
end)</code></pre>

<h2>C 侧实现要点</h2>

<h3>lua_db_register：注册 db 全局表</h3>
<p>在 <code>create_lua_state()</code> 中，加载脚本之前调用 <code>lua_db_register(L)</code>，用 <code>luaL_newlib</code> 创建并注册 <code>db</code> 全局表。每个 per-thread VM 都会执行这一步。</p>

<h3>req 表扩展</h3>
<p>为了让 Lua 侧能传递连接标识，<code>push_request_table()</code> 新增两个字段：</p>
<pre><code>lua_pushinteger(L, (lua_Integer)req->conn_id);
lua_setfield(L, -2, "conn_id");

lua_pushinteger(L, (lua_Integer)req->after_write);
lua_setfield(L, -2, "after_write");</code></pre>
<p>Lua handler 通过 <code>req</code> 参数透传给 <code>db.async_query()</code>，C 层从 Lua 表中提取这两个值。</p>

<h3>"db_pending" 哨兵检测</h3>
<p>在 <code>lua_route_dispatch()</code> 中，<code>lua_pcall</code> 成功后、<code>lua_result_to_response</code> 之前，新增检查：</p>
<pre><code>if (lua_isstring(L, -1) &&
    strcmp(lua_tostring(L, -1), "db_pending") == 0) {
    lua_pop(L, 3);
    return RES_DB_PENDING;
}</code></pre>
<p>这让 Lua 路由可以通过 <code>return "db_pending"</code> 触发与 C 路由 <code>return RES_DB_PENDING</code> 完全相同的延迟响应机制。<code>dispatch_http()</code> 中 Lua 分发段也对应增加了哨兵检测。</p>

<h3>lua_db_on_complete：IOCP 回调</h3>
<p>这是异步链的终点——DB 完成后在 IOCP 线程执行：</p>
<ol>
<li>通过 <code>lua_engine_get_state()</code> 获取当前线程的 <code>lua_State</code></li>
<li><code>lua_getglobal(L, callback_name)</code> 查找回调函数</li>
<li><code>push_db_result(L, result)</code> 将 C 结构体转为 Lua 表</li>
<li><code>lua_pcall()</code> 调用回调，获取返回的 response 表</li>
<li>解析 <code>status/content_type/body</code>，构建 HTTP 响应</li>
<li>调用 <code>db_send_response()</code> 发送到客户端</li>
</ol>

<h2>同步 vs 异步：何时用哪个？</h2>
<table>
<thead><tr><th>场景</th><th>推荐 API</th><th>理由</th></tr></thead>
<tbody>
<tr><td>服务器启动建表</td><td><code>db.exec()</code></td><td>只执行一次，不影响请求处理</td></tr>
<tr><td>快速查找配置</td><td><code>db.query()</code></td><td>亚毫秒级，阻塞可忽略</td></tr>
<tr><td>用户请求中的查询</td><td><code>db.async_query()</code></td><td>不阻塞 IOCP 线程</td></tr>
<tr><td>带用户输入的写入</td><td><code>db.async_query_params()</code></td><td>异步 + 防 SQL 注入</td></tr>
</tbody>
</table>

<h2>总结</h2>
<p>核心设计决策：</p>
<table>
<thead><tr><th>问题</th><th>方案</th></tr></thead>
<tbody>
<tr><td>跨线程回调标识</td><td>全局函数名字符串（兼容 per-thread VM）</td></tr>
<tr><td>Lua 端触发延迟响应</td><td><code>return "db_pending"</code> → C 层检测并转为 <code>RES_DB_PENDING</code></td></tr>
<tr><td>连接标识传递</td><td>req 表新增 conn_id / after_write 字段</td></tr>
<tr><td>回调中构建响应</td><td>回调返回标准 response 表，C 层统一转换</td></tr>
</tbody>
</table>
<p>Lua 脚本只需要三行就能完成异步数据库查询：调用 <code>db.async_query</code>、返回 <code>"db_pending"</code>、定义全局回调函数。C 层的 IOCP 集成、线程安全、连接生命周期管理对 Lua 完全透明。</p>
]]
    },
    {
        id = 10,
        title = "实测对比：C IOCP vs Python HTTP 服务器性能",
        tag = "性能优化",
        date = "2026-03-26",
        read_time = "7 分钟",
        author = "IOCP 开发者",
        excerpt = "用完全相同的业务逻辑（SQLite 查询 + JSON 响应），对比 C IOCP 服务器与 Python 服务器在 64 并发下的吞吐量、延迟分布，数据说话。",
        body = [[
<h2>背景</h2>
<p>「C 写 HTTP 服务器比 Python 快」是常识，但<strong>快多少？</strong>是个值得用数字回答的问题。</p>
<p>本次测试使用同一个 SQLite 数据库文件，实现完全等价的接口：</p>
<ul>
<li><strong>C 服务器</strong>（端口 8080）：本项目 IOCP 异步服务器，Lua 脚本路由，异步 SQLite 线程池查询</li>
<li><strong>Python 服务器</strong>（端口 8081）：FastAPI + uvicorn + aiosqlite，主流 Python 异步 Web 栈</li>
</ul>
<p>接口：<code>GET /blog/api/posts</code>，执行 <code>SELECT id, title, tag, date, read_time, author, excerpt FROM blog_posts ORDER BY id ASC</code>，返回 JSON。</p>

<h2>测试环境与方法</h2>
<table>
<thead><tr><th>项目</th><th>说明</th></tr></thead>
<tbody>
<tr><td>测试工具</td><td>自制 bench_posts.py（Python 标准库 http.client）</td></tr>
<tr><td>模式</td><td>Keep-Alive，64 个线程各复用一条 TCP 连接</td></tr>
<tr><td>总请求数</td><td>1984（64 × 31）</td></tr>
<tr><td>数据量</td><td>9 条记录，响应体 2748 字节</td></tr>
<tr><td>网络</td><td>本机 loopback（127.0.0.1），消除网络抖动干扰</td></tr>
<tr><td>预热</td><td>每服务 20 个预热请求后再计时</td></tr>
</tbody>
</table>

<h2>完整测试数据</h2>
<table>
<thead><tr><th>指标</th><th>C IOCP</th><th>Python</th><th>差距</th></tr></thead>
<tbody>
<tr><td>吞吐量 (RPS)</td><td><strong>5,061</strong></td><td>710</td><td>C 快 <strong>7.1×</strong></td></tr>
<tr><td>总耗时</td><td>0.392 s</td><td>2.794 s</td><td>C 快 7.1×</td></tr>
<tr><td>延迟 avg</td><td>6.49 ms</td><td>86.96 ms</td><td>C 低 13.4×</td></tr>
<tr><td>延迟 p50</td><td>5.28 ms</td><td>83.13 ms</td><td>C 低 15.7×</td></tr>
<tr><td>延迟 p95</td><td>15.25 ms</td><td>118.37 ms</td><td>C 低 7.8×</td></tr>
<tr><td>延迟 p99</td><td>24.11 ms</td><td>196.78 ms</td><td>C 低 <strong>8.2×</strong></td></tr>
<tr><td>延迟 min</td><td>0.71 ms</td><td>2.22 ms</td><td>C 低 3.1×</td></tr>
<tr><td>延迟 max</td><td>47.34 ms</td><td>342.24 ms</td><td>—</td></tr>
<tr><td>错误数</td><td>0</td><td>0</td><td>持平</td></tr>
</tbody>
</table>

<h2>数字背后：为什么差 7 倍？</h2>
<p>7 倍的吞吐量差距不是信仰问题，是几个可量化的因素叠加：</p>

<h3>1. 内存分配与 GC 压力</h3>
<p>C 服务器使用<strong>对象池</strong>（预分配 4096 个连接节点 + IO 节点），请求处理全程零 malloc。Python 每个请求会触发 asyncio 任务对象、aiosqlite Cursor、JSON 序列化的字符串、HTTP 响应对象等大量小对象分配，GIL 仍然限制 CPython 的并发对象操作。</p>

<h3>2. 线程模型与上下文切换</h3>
<p>C IOCP 使用内核级完成队列，16 个 worker 线程从不主动休眠——<code>GetQueuedCompletionStatus</code> 在有事件时立即返回，CPU 时间片利用率极高。uvicorn 的事件循环（asyncio）在 I/O 等待期间会切换协程，每次 <code>await</code> 都有一次协程切换开销。</p>

<h3>3. SQLite 查询路径</h3>
<p>C 服务器将 SQLite 操作卸载到独立<strong>线程池</strong>，查询完成后通过 <code>PostQueuedCompletionStatus</code> 将结果回投 IOCP，IOCP 工作线程全程不阻塞，CPU 持续处理其他请求。aiosqlite 底层同样使用线程池执行器，但协程切换和异步包装层引入了额外延迟。</p>

<h3>4. 序列化开销</h3>
<p>C 服务器的 JSON 序列化在 Lua 脚本中完成（纯字符串拼接），最终结果直接写入发送缓冲区。Python 的 <code>JSONResponse</code> 底层调用 <code>json.dumps</code>，CPython 下是纯解释执行，处理包含嵌套对象的列表时开销显著高于 C 字符串操作。</p>

<h2>延迟分布的差异</h2>
<p>p50（中位数）差距（5.28 ms vs 83.13 ms）是最能说明问题的指标：</p>
<ul>
<li>C 服务器有一半请求在 5ms 内完成，说明<strong>正常路径非常短</strong>：接收 → SQLite → 序列化 → 发送，全程无锁竞争</li>
<li>Python 的 p50 高达 83ms，意味着即使"中等"请求也需要等待事件循环调度、协程唤醒、GIL 轮转</li>
</ul>
<p>p99 的 8.2× 差距（24ms vs 197ms）反映的则是<strong>尾延迟</strong>——高并发下偶发的 GC 停顿、线程调度抖动在 Python 中被放大得更明显。</p>

<h2>Python 并不是输家</h2>
<p>710 RPS 的 Keep-Alive 吞吐量对于绝大多数真实业务场景已经完全够用。Python 的优势在于：</p>
<ul>
<li>开发速度：同样的业务逻辑，Python 写 30 行，C+Lua 写 80 行</li>
<li>生态丰富：ORM、鉴权、缓存、消息队列等开箱即用</li>
<li>可维护性：类型注解、自动文档（FastAPI 自带 /docs）</li>
</ul>
<p>选 C 的场景：<strong>高并发 + 低延迟 + 资源受限</strong>（嵌入式、边缘计算、百万 QPS 量级）。选 Python 的场景：<strong>快速迭代 + 中等流量 + 团队熟悉度优先</strong>。</p>

<h2>复现方法</h2>
<pre><code># 1. 启动 C 服务器（bin/ 目录下）
.\server2.exe

# 2. 启动 Python 等价服务
cd bin
pip install fastapi uvicorn aiosqlite
python py_server.py           # 监听 :8081

# 3. 运行压测对比
python bench_posts.py 64 2000 --keepalive</code></pre>

<h2>小结</h2>
<p>7× 的吞吐量差距来自 C IOCP 在<strong>内存管理、线程模型、I/O 路径</strong>三个层面的系统性优化，而非某一个单点技巧。如果 Python 版本是性能基线，那么从 Python 迁移到 C IOCP，等于免费获得 7 台机器的算力——或者说，用 1/7 的服务器资源跑相同的流量。</p>
<blockquote>性能不是免费的——C 需要手动管理内存、处理并发边界、写更多代码。是否值得，取决于你的流量规模和对延迟的敏感程度。</blockquote>
]]
    },
}

return POSTS