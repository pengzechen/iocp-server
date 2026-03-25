# Project Copilot Instructions

## 配置系统（Config System）

本项目使用 **Lua 脚本作为配置文件**（`config.lua`），由 `Src/mod/config.c` 实现读取，
全局配置结构体为 `server_config_t g_cfg`（声明于 `Src/mod/config.c` 中的 `main2.c`）。

### 文件结构

```
Src/mod/config.h   — server_config_t 结构体定义 + 公共接口声明
Src/mod/config.c   — 配置加载实现（Lua state、默认值、安全校验）
bin/config.lua     — 用户配置文件（运行时读取）
```

### config.lua 的分组结构

配置文件分为三个全局 table，每个 table 对应一组功能：

```lua
server = { ... }   -- 网络、IOCP、路径、请求限制、优雅关机
log    = { ... }   -- 日志文件、级别、大小限制
static = { ... }   -- 静态文件缓存扫描间隔和内存上限
```

### 添加新配置项的完整步骤

**当需要为某个功能添加可配置参数时，必须同时修改以下四处，缺一不可：**

#### 第一步：`Src/mod/config.h` — 在 `server_config_t` 中添加字段

```c
typedef struct {
    // ... 已有字段 ...

    /* 新分组或在已有分组末尾增加 */
    int  new_field;    /* 说明，默认 xxx */
} server_config_t;
```

- 整数/布尔用 `int`，字符串路径用 `char name[256]`
- 必须用中文注释写明用途和默认值

#### 第二步：`Src/mod/config.c` — 三处都要改

**2a. `config_set_defaults()` 中设置默认值：**

```c
static void config_set_defaults(server_config_t *cfg)
{
    // ... 已有 ...
    cfg->new_field = 默认值;
}
```

**2b. `config_load()` 对应 table 的读取块中增加读取：**

- 整数字段用 `get_int_field(L, "lua_key", &cfg->new_field);`
- 字符串字段用 `get_str_field(L, "lua_key", cfg->new_field, sizeof(cfg->new_field));`
- 如果是新 table 分组，仿照 `[server]` / `[log]` / `[static]` 块添加：

```c
lua_getglobal(L, "new_group");
if (lua_istable(L, -1)) {
    get_int_field(L, "lua_key", &cfg->new_field);
}
lua_pop(L, 1);
```

**2c. 底部安全约束块中加范围校验：**

```c
if (cfg->new_field < MIN || cfg->new_field > MAX)
    cfg->new_field = 默认值;
```

#### 第三步：`config_dump()` 中添加打印

```c
printf("  new_field         : %d\n", cfg->new_field);
```

#### 第四步：`k_default_config[]` 模板字符串中添加对应 Lua 行

```c
"    new_key          = 默认值,   -- 说明\n"
```

注意：模板字符串只能包含 ASCII 字符，不能写中文（避免编译器字符集警告）。

#### 第五步：在 `main2.c` 中使用新字段

将原来的硬编码值替换为 `g_cfg.new_field`。

---

### 现有字段速查表

| 字段 | Lua table | Lua key | 类型 | 默认值 |
|------|-----------|---------|------|--------|
| `port` | `server` | `port` | int | 8080 |
| `iocp_threads` | `server` | `iocp_threads` | int | 0（auto） |
| `conn_pool_size` | `server` | `conn_pool_size` | int | 4096 |
| `accept_pool_size` | `server` | `accept_pool_size` | int | 16 |
| `max_body_size` | `server` | `max_body_size` | int | 16MB |
| `drain_timeout_sec` | `server` | `drain_timeout` | int | 30 |
| `www_root` | `server` | `www_root` | char[256] | `./www` |
| `scripts_dir` | `server` | `scripts_dir` | char[256] | `./scripts` |
| `log_file` | `log` | `file` | char[256] | `server.log` |
| `log_level` | `log` | `level` | int（string解析）| 0（info）|
| `log_max_mb` | `log` | `max_mb` | int | 10 |
| `static_scan_interval` | `static` | `scan_interval` | int | 10 |
| `static_cache_mb` | `static` | `cache_mb` | int | 50 |

### 注意事项

- `log_level` 在 `config.lua` 中写字符串（`"info"` / `"debug"` / `"warn"` / `"error"`），`config.c` 中由 `parse_log_level()` 转为整数
- `accept_pool_size` 上限为 32（受 `main2.c` 中静态数组 `g_accept_ctx[ACCEPT_POOL_SZ]` 约束），安全校验中硬性限制
- 所有字段在文件缺失或解析失败时均回落到 `config_set_defaults()` 中的默认值，服务器不会因配置错误而崩溃
- `config.c` 中的字符串字面量（`k_default_config`）只允许 ASCII，否则 MinGW 会产生 hex escape 警告
