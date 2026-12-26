# Issue #15：日常同步 HTTP 传输层

## 改造边界

Qt HTTP Server 仅用于日常同步接口。本次使用 Qt Network 的 `QTcpServer`、`QTcpSocket`
和 MIT 许可的 llhttp 9.5.0 生成版 C parser，静态嵌入，不引入新的运行时 DLL。
固定源版本、原始许可及文件校验位于 `third_party/llhttp/`。CMake 配置阶段验证其 SHA-256。

以下业务语义保持不变，旧 Android v1.2.3 无须更新：

- `/health` 健康检查。
- `POST /sync/submit`：`X-Batch-ID`、ZIP、原同步幂等与中文业务错误、迁移中 409。
- `POST /sync/fetch`：日期列表或区间、ZIP 路径与文本内容、原错误码。
- `POST /sync/fetch-index`：日期列表或区间、JSON 索引及原错误码。

`HttpServer::dispatch` 仍在 `SyncService` 所在线程同步调用现有服务，
不会将 SQLite 连接交给其他线程。二维码 URL、指定 IPv4 网卡监听、迁移专用
HTTPS/TLS 服务、日报/备份/迁移事务、应用访问保护均不改动。
HTTP 服务仍用于原局域网同步场景，不额外引入公网监听或认证协议。

## 流量与生命周期约束

| 类型 | 默认值 |
| --- | ---: |
| 同时处理连接 | 8 |
| 请求行与初始请求头原始字节 | 16 KiB |
| 请求目标 | 2048 字节 |
| 请求头与 trailer 字段总数 | 64 |
| submit 压缩包请求体 | 10 MiB |
| 其他接口请求体 | 64 KiB |
| 所有活跃请求体保留额度总和 | 32 MiB |
| 等待初始请求头 | 5 秒 |
| 请求体空闲超时 | 15 秒 |
| 请求绝对时限 | 60 秒 |
| 响应写出空闲超时 | 15 秒 |
| 响应写出绝对时限 | 60 秒 |
| keep-alive 空闲超时 | 10 秒 |

上述限制独立于业务原有的 **ZIP 解压后 5 MiB**、日期数量及合并约束，
不替代业务验证。传输层不将异常报文误报为同步成功，也不使用旧客户端将数据
视为不可重试的 ZIP 业务错误文字。客户端断开、超限、超时、服务停止时释放额度。
Qt socket 收发按 64 KiB 窗口控制，分片读入，并限制事件循环的单次处理量。
fetch ZIP 响应避免多个大型响应并行堆积，繁忙请求得到可重试的 503。

接受 HTTP/1.0 与 HTTP/1.1，支持分片输入、Content-Length、合法 chunked、
Expect: 100-continue、keep-alive 及按连接顺序响应 pipelining。
保留正常 path/query/percent encoding 的路由行为；HTTP absolute-form 仅作本地路由，
Host 与目标 authority 必须相符，不会转发请求。拒绝 CL/TE 歧义、重复关键字段、
非法 Host、升级请求、过时折行与不合法/超限消息；trailer 不可改写 framing 或批 ID。
报文不完整或解析失败时不得进入业务方法。stop/restart 使用 generation 隔离旧回调。

## 验证

`test/test_http_transport.cpp` 使用临时目录、SQLite 和真实 loopback TCP，
涵盖业务兼容、连接生命周期、资源上限与异常 HTTP，不接触正式日报。运行：

```powershell
ctest --test-dir <build> -C Release --output-on-failure
```

`JustDidHttpFixture` 为 EXCLUDE_FROM_ALL 的测试专用本地服务，用于既有 Python
客户端及协议对照；它只允许 Windows 的 D:/JustDid-15-Test 下的新建或空隔离目录。
另提供 `--seed-preview-only` 模式，严格限定新建或空的
D:/JustDid-15-Test/Acceptance-Preview/acceptance-data，通过实际 DataManager
生成今天、昨天两条 PC 合成日报后直接退出，不监听网络。
不属于便携发行包，不能把它指向正式数据。
测试通过不等同于许可已满足，发行对应源码、完整第三方告示及实际 PE 依赖校验
由独立许可与打包流程处理（见 issue15-license.md）。
