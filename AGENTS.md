# AGENTS.md

C++ 标准:遵循 `cpp-enterprise` skill(标准版本 1.2.1,以 submodule 固定)。本文件只写本仓库的事实、差异和已知差距,不重复标准。

## 标准来源

- `cpp-enterprise` 固定在 `.opencode/skills/cpp-enterprise`(submodule,gitlink 锁版本;当前 `a813908`)。OpenCode 以项目级 skill 发现,不依赖全局安装。
- 升级:`git submodule update --remote .opencode/skills/cpp-enterprise`,再提交 gitlink。

## 构建与测试

- 要求:CMake ≥ 3.15(低于标准建议的 3.20,属已知差异;升级需评估),C++17(MSVC 2017+ / GCC 9+)。
- 配置:`cmake -S . -B build`
- 构建:`cmake --build build --config Release`
- 自测:`.\build\Release\engine_tests.exe`(README 预期 `checks: 410, failures: 0`)
- 压测:见 `BENCHMARK.md` 与 `tests/`
- 平台检查:`powershell -NoProfile -ExecutionPolicy Bypass -File .opencode\skills\cpp-enterprise\assets\check-platform.ps1 -ReportOnly`;Linux/macOS 用 `REPORT_ONLY=1 sh .opencode/skills/cpp-enterprise/assets/check-platform.sh .`(本机直接 `& script.ps1` 会因 AuthorizationManager 失败,必须走 Bypass)

## 布局

- 公共头:`include/engine/`(平台无关)
- 平台感知头:待建立 `include/engine/platform/handle.h`
- 平台实现:待建立 `src/platform/{win32,posix}/`
- 业务模块:`src/{core,governance,security,observability,script_engine,concurrency}/`
- 测试:`tests/`

## 依赖

- 零第三方依赖是默认立场(见 README 与 `include/engine/compat.h`)。
- 引入任何库前写 ADR 并更新能力表;厂商头只能出现在将来的 `src/adapters/<lib>/`。

## 质量属性目标

- 当前基线:`BENCHMARK.md` 的本机参考值(32 线程,非承诺值);p99 门禁尚未建立。
- NFR 目标表:待建立 `docs/nfr-targets.md`(模板见 skill `assets/nfr-targets.md`)。
- 已有机制:有界线程池、断路器、限流、健康检查(见 README)。
- 尚未覆盖:超时预算、故障注入、24h 长稳、性能回归门禁(`tests/perf_test.cpp` 仅手动运行)。

## 已知差距

1. 句柄类型:`Connection` 用 `int` 存 socket,Win64 会截断;应改为平台 `SocketHandle`。
2. 平台宏散落在 `src/main.cpp`、`src/core/server.cpp`、`src/core/connection.cpp`、`src/observability/logger.cpp`;应下沉到平台层。
3. `compat.h` 在公共头里用 `#ifdef` 写实现;应拆成平台声明头 + 各平台 `.cpp`。
4. 构建文件未入库:`CMakeLists.txt` 在工作区存在但未被 git 跟踪,且 `.gitignore` 的 `*.txt` 会继续忽略它(需加 `!CMakeLists.txt`)。
5. CI 只有 `.github/workflows/standards.yml`:检查器自测 + platform 报告(`-ReportOnly`);构建、单测、覆盖率、sanitizer 门禁仍缺。
6. 安全:无威胁模型;Release 硬化编译选项未确认;无 SAST/secret scan。
7. 测试:仅单测与手工压测;无集成/契约/E2E、覆盖率门禁与 fuzz。
8. 交付:无产物签名/SBOM、无版本发布与迁移流程。
9. 注释为英文,尚未按 1.2.1 中文化;按"新增/修改注释用中文,触碰文件时顺带转换"执行。
10. 架构:缺模块依赖图、状态所有权与启动/关闭顺序说明;错误码与降级矩阵尚未登记。
11. 交付:Git 分支保护/提交规范/CODEOWNERS 未配置,tag 与 CHANGELOG 未建立对应关系。
12. 运维:无 runbook、崩溃 dump 归档与符号服务、RPO/RTO 未定义。
13. 工具链:仓库无 `.clang-format`/`.clang-tidy`/`.gitattributes`;应从 `.opencode/skills/cpp-enterprise/assets/` 复制基线后再接入 CI。

## 例外

- `tests/` 允许平台宏用于启动和清理,不参与业务逻辑。
