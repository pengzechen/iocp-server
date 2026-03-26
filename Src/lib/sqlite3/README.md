# SQLite Amalgamation

此目录需要放置 SQLite 源码（amalgamation 形式）。

## 需要的文件

- `sqlite3.h`  — SQLite 头文件
- `sqlite3.c`  — SQLite 完整实现（amalgamation）

## 获取方式

从官网下载：https://www.sqlite.org/download.html

选择 **Source Code** 栏目中的 **sqlite-amalgamation-xxxxxxx.zip**，
解压后将 `sqlite3.h` 和 `sqlite3.c` 复制到本目录即可。

或者在命令行中执行本目录下的 `download.ps1` 脚本自动下载。
