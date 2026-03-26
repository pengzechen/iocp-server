-- =============================================================
-- config.lua  (auto-generated, edit and restart to apply)
-- =============================================================

-- network / IOCP
server = {
    port             = 8080,
    iocp_threads     = 0,             -- 0 = auto (CPU cores x 2)
    conn_pool_size   = 4096,
    accept_pool_size = 16,            -- max 32
    max_body_size    = 16 * 1024 * 1024,
    drain_timeout    = 30,            -- graceful-shutdown wait (sec)
    www_root         = "./www",
    scripts_dir      = "./scripts",
}

-- logging
log = {
    file    = "server.log",
    level   = "info",   -- info / debug / warn / error
    max_mb  = 10,
}

-- static-file cache
static = {
    scan_interval = 10,   -- background dir-scan interval (sec)
    cache_mb      = 50,   -- in-memory cache limit (MB), 0 = unlimited
}

-- database (async query)
database = {
    path     = "./data.db",   -- SQLite database file
    pool_min = 2,             -- thread pool min threads
    pool_max = 8,             -- thread pool max threads
}
