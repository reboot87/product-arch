# Production Engine - 企业级高性能稳定引擎

这是一个基于 C++17 实现的生产级脚本驱动引擎，旨在提供一个极其稳定、高性能且可扩展的底层核心，同时允许通过外部 Python 脚本灵活定义业务逻辑。

## 核心特性 (7 大企业级特性)
1.  **高可用性 (High Availability)**: 采用单 Acceptor + 有界线程池模型，防止因请求突发导致内存耗尽。
2.  **高性能 (High Performance)**: 核心路由 $\mu s$ 级延迟，支持长连接 (Keep-Alive) 和非阻塞 I/O 调度。
3.  **安全性 (Security)**: 内置 HS256 JWT 认证、API Key 校验和令牌桶算法速率限制。
4.  **可维护性 (Maintainability)**: 采用“改脚本而非改代码”模式，业务逻辑与核心引擎完全解耦。
5.  **可扩展性 (Extensibility)**: 插件化脚本引擎接口，支持快速扩展其他脚本语言。
6.  **容错性 (Fault Tolerance)**: 具备断路器 (Circuit Breaker) 机制，防止级联故障；脚本崩溃不影响核心进程。
7.  **可观测性 (Observability)**: 实时管理仪表盘 (`/debug/dashboard`)、请求追踪 (`/debug/trace`)、Prometheus 指标 (`/metrics`) 和结构化 JSON 日志。

## 端点总览

| 端点 | 说明 | 认证 |
| :--- | :--- | :--- |
| `GET /health` | 存活探针 (Liveness) | 无需 |
| `GET /ready` | 就绪探针 (Readiness) | 无需 |
| `GET /metrics` | Prometheus 指标 | 无需 |
| `GET /stats` | 运行状态摘要 | 无需 |
| `GET /debug/dashboard` | **实时管理仪表盘 (HTML, 含并发卡片)** | 无需 |
| `GET /debug/vars` | **系统状态 JSON (20+ 字段)** | 无需 |
| `GET /debug/trace` | **最近 100 条请求追踪 JSON** | 无需 |
| `POST /api/*` | 业务 API (`/api/*` 前缀交给脚本，其余路径原生 404) | 按配置 |

## 实时监控与可观测性

引擎内置一个**零依赖的实时管理控制台**，无需安装 Grafana 或任何外部工具：

### 1. 管理仪表盘 (可视化)
直接在浏览器打开：
```
http://localhost:8080/debug/dashboard
```
页面每 1 秒自动刷新，展示：
- **状态卡片**: 运行状态、启动时间、活跃连接、**IN-FLIGHT 当前并发**、**历史峰值并发**、队列深度、已接受/已服务/已拒绝请求、写失败数、断路器状态、限流统计、脚本数量、健康状态。
- **吞吐双曲线**: 实时 `req/s`（实线）与 `in-flight` 并发（虚线）叠加的 SVG 趋势图（60 个采样点）。
- **实时请求流**: 表格展示最近 100 条请求的时间 (毫秒精度)、ID、客户端 IP、方法（彩色徽章）、路径、状态码（2xx 绿 / 4xx 橙 / 5xx 红胶囊）、耗时（含延迟条）。
- **细节透视**: 点击任意一行，展开查看该请求的**完整 Request Body 和 Response Body**。
- **运维控制**: 顶部 `Pause/Refresh` 按钮可冻结页面观察现场，过滤框按路径/方法/状态码实时筛选请求行。
- **细节透视**: 点击任意一行，展开查看该请求的**完整 Request Body 和 Response Body**。

### 2. 结构化 JSON 接口
- **系统状态**: `curl http://localhost:8080/debug/vars`
  - 返回运行状态、连接池容量/拒绝数、队列深度、各计数器、断路器状态、限流统计、脚本目录等字段。
- **请求追踪**: `curl http://localhost:8080/debug/trace`
  - 返回最近 100 条请求的 JSON 数组 (按时间倒序)，包含每条的完整请求体和响应体。

### 3. Prometheus 指标 (接入专业监控)
- `curl http://localhost:8080/metrics` $\rightarrow$ 标准 Prometheus 文本格式，可直接接入 Grafana。

> 说明: `/debug/*` 与运维端点始终免认证，便于本地排查；生产环境可通过防火墙或反向代理限制其访问。

## 快速开始

### 1. 编译构建
本项目要求 CMake $\ge$ 3.15 和 C++17 编译器 (推荐 VS2017+ 或 GCC 9+)。

```powershell
# 创建构建目录
mkdir build
cd build

# 配置项目
cmake ..

# 编译 Release 版本
cmake --build . --config Release
```

### 2. 启动服务器
使用配置文件启动引擎：
```powershell
.\Release\engine.exe --config ..\..\config\engine_config.json --port 8080
```

### 3. 验证功能
#### A. 基础运行状态
- **健康检查**: `curl http://localhost:8080/health` $\rightarrow$ 返回 `OK`
- **就绪状态**: `curl http://localhost:8080/ready` $\rightarrow$ 返回 `ready`
- **运行指标**: `curl http://localhost:8080/metrics` $\rightarrow$ 返回 Prometheus 格式指标

#### B. 业务逻辑 (脚本路由)
默认配置下，引擎把 **`/api/*`** 前缀的请求交给 `scripts/business_logic.py` 中的 `handle_request(params)` 函数；其余路径由引擎原生处理（不存在即 404）。
- **测试接口**: `curl http://localhost:8080/api/hello`
- **预期返回**: `{"message":"Hello, World!"}` (状态 200)

**脚本返回值契约** (`handle_request` 返回 JSON 字符串):
| 字段 | 作用 |
| :--- | :--- |
| `status` | HTTP 状态码 (省略默认 200, 引擎自动生成原因短语如 `404 Not Found`); **不会出现在响应体中** |
| `body` | 直接作为响应体返回 (省略时返回其余所有字段的 JSON) |
| 其余字段 | 作为业务负载原样返回 |

示例 — 未知接口返回真正的 404:
```python
return json.dumps({"status": 404, "body": json.dumps({"error": "Unknown endpoint"})})
```

#### C. 修改业务逻辑
无需重新编译，直接编辑 `scripts/business_logic.py` $\rightarrow$ 重启服务器 $\rightarrow$ 即时生效。

## 验证与压测

### 1. 运行单元测试
验证所有核心组件（加密、JSON、线程池、认证等）的正确性：
```powershell
.\Release\engine_tests.exe
```
*预期结果：`checks: 410, failures: 0`*

### 2. 运行性能基准测试 (并发验证)
量化测量 32 线程并发下的延迟、吞吐量，并**实时采样服务端并发计数器**（即仪表盘渲染的数据）：
```powershell
# 终端1: 启动高配置服务器 (限流/队列已调高，专供压测)
.\Release\engine.exe --config config\engine_bench.json --port 18100

# 终端2: 运行压测 (端口 线程数 每线程请求数)
.\Release\engine_perf.exe 18100 32 200
```
输出列: `avg/p50/p95/p99 us`(延迟)、`qps`(吞吐)、`2xx/shed/fail`(结果分布)、`srv infl`(压测中服务端瞬时并发)。

**已验证的参考结果** (32线程 x 200请求 = 6400/端点):
| 端点 | avg | p99 | QPS | 2xx | 结果 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `/health` (C++原生) | ~5.8 ms | ~18 ms | **~5260** | 6400/6400 | PASS |
| `/api/hello` (Python脚本) | ~7.8 ms | ~21 ms | **~3980** | 6400/6400 | PASS |

服务端计数器实证: `accepted=12889 served=12888 rejected=0 peak_in_flight=16`。

### 3. 从仪表盘观察并发效果
压测运行时开着 `http://localhost:18100/debug/dashboard`，每 2 秒可见:
- **IN-FLIGHT now** 卡片: 实时并发处理数 (压测中采样到 1→2→3→6→12 波动, 顶到 16);
- **Peak in-flight** 卡片: 历史最高并发 = **16** (等于线程池线程数, 证明池被完全压满);
- **Served** 与 **Throughput 火花线**: 压测中 1 秒内从 105 → 9694 快速爬升;
- **Live Request Trace**: 时间戳精确到毫秒, 交错显示 32 线程的并发请求行;
- 任意点击一行, 展开查看该并发请求的完整收发内容。

> 提示: 本机端口 8080-8099 可能被 Windows 端口排除范围占用 (bind 报 `10013`), 建议使用 18100+ 端口。


## 配置文件说明 (`config/engine_config.json`)
| 字段 | 说明 | 推荐值 |
| :--- | :--- | :--- |
| `server.thread_pool_size` | 工作线程数 | CPU 核心数 $\times$ 2 |
| `server.queue_capacity` | 最大请求队列长度 | 1024 - 4096 |
| `server.script_directory` | 脚本存放绝对路径 | `E:/aiwork/production_engine/scripts` |
| `security.enable_auth` | 是否开启 JWT/APIKey 认证 | `false` (开发), `true` (生产) |
| `security.rate_limit_per_second` | 每秒允许的最大请求数 | 100+ |
