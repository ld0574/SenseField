# 听野 SenseField 1.0.0 平台大版本更新

Android 10 及以上，arm64；版本名称 `1.0.0`，内部版本号 `versionCode 31`（2026-12-23）。

听野 1.0.0 标志着项目从「《王者荣耀》与《开心消消乐》两款硬编码游戏辅助」正式演进为**「零代码低训练游戏辅助平台 + App 能力商店」**，并同步发布面向公众与无障碍传播的 **30 秒 5° 管状视野互动体验** 与 **中英双语 Media & Impact Kit**。

## 1.0.0 核心变更

### 1. App 能力商店与动态 `.sfpack` 运行时（Android）
- 新增免登录、免费、大字单列无障碍**能力商店**（`CapabilityStoreActivity`）：自动置顶本机已安装游戏的对应能力包，支持三级信任标识（官方认证 / 社区测试 / 本地自测）、装前声音/语音/触觉三通道试听、断点/原子校验安装、版本升级与卸载。
- 新增 **`.sfpack` 实时辅助运行容器**（`PackLiveService` 与 `PackAssistActivity`）：基于单次授权的 `MediaProjection` 读取可见画面，驱动原生通用视觉原语与纯沙盒 Lua 5.4.7 规则层，复用 `CueSettings` 与 `CueDispatcher` / `CuePlayer` 输出方位提示；规则异常连续 3 次自动熔断暂停。
- 支持创作者**本地 `.sfpack` 自测包直装**（强制标记为「本地自测包」并显示醒目提醒），以及免登录匿名**游戏心愿单投票**与**改版/误报反馈**。
- 原有《王者荣耀》（小地图 YOLOX-ncnn 实时感知）、《开心消消乐》（120 关棋盘引导）、按需模型下载、离线固定语音与可选语音/画面助手全部保留并保持兼容。

### 2. Native C++17 通用视觉原语 + 纯净 Lua 5.4.7 沙盒
- 在 `native/` 与 Android NDK 中锁定集成上游 Lua `5.4.7`（SHA-256 校验），编译期物理排除 `io`、`os`、`package`、`debug`、`coroutine`、`linit` 等文件；运行时拒绝二进制字节码、剥离危险全局符号，并实施 **2 MiB 内存上限**、**50,000 指令 / 5 ms 墙钟中断**与连续异常熔断。
- 新增 `libsfpack_runtime.so` 与 `libpack_runtime_jni.so`（均满足 Android 15+ 16 KB ELF 页对齐），提供 ROI 8×8 零均值亮度 / 4×4 色度 / 64-bit dHash 描述子、8 方位声像计算、多模板状态观察器与 OCR 像素变更节流门控。

### 3. `.sfpack` v1 开放协议、安全门禁与能力商店后端
- 新增 `python/mapassist/sfpack/` 协议校验、静态 Lua 扫描 + 原生 Lua 5.4.7 沙盒实测压测、4 套声明式起步模板（王者雷达、斗地主回合提示、金铲铲商店提示、英雄联盟手游小地图雷达）、CLI（`sensefield-sfpack` / `scripts/sfpack_cli.py`）与免费 GPU（ModelScope / Colab）YOLOX 训练 `.ipynb` 配方导出。
- 在现有 FastAPI 助手网关中扩展 `/v1/store/` 能力商店接口（SQLite + 文件系统）：支持目录 ETag/304、Range 断点下载、创作者投稿自动门禁 + 沙盒压测、管理员审核与下架、匿名心愿单投票与反馈；提供 `deploy/assistant/nginx.store.location.conf` 增量反代配置，原地更新零破坏。

### 4. 零代码 Web 训练工坊（`studio/`）
- 纯前端静态应用，截图仅在浏览器本地处理、绝不上传服务器：支持 Top-10 模板预设、Canvas 圈选 ROI、浏览器本地编译与原生 C++ 逐比特一致的 8×8 描述子、实时 Lua 静态体检、Web Crypto SHA-256 确定性导出 `.sfpack`（直接导入 Android 本地自测）以及免费 GPU `.ipynb` 导出。
- 随 `.github/workflows/website.yml` 统一构建并自动发布至 GitHub Pages（`/SenseField/studio/`）。

### 5. 官网 30 秒 5° 管状视野互动体验与双语 Impact Kit（`website/`）
- 官网新增 `#tunnel` 30 秒对照体验（前 15 秒纯 5° 视野洞 vs 后 15 秒同视野洞 + 立体声方位提示），中英双语切换，直接衔接用户心声与适配许愿。
- 新增独立双语媒体与国际无障碍影响资料页 `website/impact.html`（UN CRPD 第 30 条、Zero Project / ITU AI for Good / TEDx 叙事定位，并直连 Web 工坊与 30 秒体验）。

## 升级与部署前提

- **Android 升级**：`1.0.0 / versionCode 31` 严格高于既有 `0.4.8 / code30`、`0.4.9 / code26` 与 `0.4.7 / code24`；使用相同发布签名证书即可直接覆盖安装，保留本地设置，无需卸载。
- **服务端更新**：现有 `/data/wwwroot/sf/` 节点按 [1.0.0 服务端更新](SERVER_UPDATE.md) 原地覆盖源码、合并 `/v1/store/` Nginx 规则并重启，原有 `gateway.json`、私有 `game-models/` 与配额库保持不变。

## 验证范围与发布边界

- **本轮已完成并通过的自动化验证**：
  - Native C++17 + Lua 5.4.7 沙盒（含越狱/死循环/OOM 攻防）：CTest 全部通过；
  - 跨栈一致 E2E：Web Studio JS 描述子、Python 与 C++ 逐比特一致，Studio 导出 `.sfpack` 通过 Python 与原生 Lua 5.4.7 压测；
  - Python 全量测试套件（含 `.sfpack`、商店 API、直接启动联调、公开仓门禁与发布工具回归）全部通过；
  - Android JVM 单元测试（含能力商店、`.sfpack` 校验、`ReadOnlyGuard`、`WordingGuard`、`InformedConsentContractTest`）、`:app:assembleDebug`、R8 混淆压缩 `:app:assembleRelease`（含 9 个 16 KB 对齐 `.so`、856 个真实内置语音与 40 MB 包体检查）及 `:app:lintDebug` 全部通过；
  - Web Studio 与官网 `verify`、单测、TypeScript 检查与生产构建全部通过；
  - 公开仓库安全与隐私扫描（`scripts/check_public_repo.py`）与 `git diff --check` 全部通过。
- **尚未完成的发布与实机动作（如实记录）**：
  - 本次源码提交与 `v1.0.0` 标签不包含私有签名证书；最终签名 `sensefieldv1.0.0.apk` 需由维护者在具备本机 keystore 的环境运行 `bash scripts/build_android_preview.sh` 生成，并在核对 SHA-256 后上传至 Gitee / GitHub Release 与更新公网 `/apk/latest.json`（在此之前，公网已发布的最新签名包仍为 `0.4.8 / code30`）；
  - 新模块（能力商店与 `PackLiveService` 实时录屏辅助）尚未在 Android 真机完成对局实测与听感验收；OCR 原语目前提供通用节流门控与接口契约，轻量化中文 OCR 权重按后续能力包按需下发。
