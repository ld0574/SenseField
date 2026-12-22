# 发布与交付

当前源码大版本为 **[听野 1.0.0](1.0.0/RELEASE_NOTES.md)**（Android `versionCode 31`，支持 Android 10 及以上的 arm64 设备），对应标签 `v1.0.0`。

1.0.0 在保留《王者荣耀》、《开心消消乐》（120 关）、按需模型下载与语音/画面助手的基础上，正式落地**免登录 App 能力商店**、**`.sfpack` v1 与纯沙盒 Lua 5.4.7 原生引擎**、**零代码 Web 训练工坊（`studio/`）**、**能力商店服务端接口（`/v1/store/`）**及官网 **30 秒 5° 管状视野互动体验与双语 Impact Kit**。

正式签名 `sensefieldv1.0.0.apk` 需由维护者使用既有证书运行 `bash scripts/build_android_preview.sh` 构建并核验后同步至 Gitee Release、GitHub Release 与固定网站 `/apk/latest.json`。在此之前，公网已同步的上一版签名公开测试包为 [听野 0.4.8](0.4.8/RELEASE_NOTES.md)（`versionCode 30`）。

| 材料 | 用途 |
| --- | --- |
| [1.0.0 版本说明](1.0.0/RELEASE_NOTES.md) | 1.0.0 平台大版本变更、验证范围与发布边界 |
| [1.0.0 安装指引](1.0.0/installation-guide.txt) | 安装、升级、能力商店授权及使用说明 |
| [1.0.0 更新摘要](1.0.0/UPDATE_SUMMARY.txt) | 应用内更新弹窗文案（3 行 / 100 字内） |
| [1.0.0 服务端更新](1.0.0/SERVER_UPDATE.md) | 原地升级 `/data/wwwroot/sf/` 并接入 `/v1/store/` 能力商店 |
| [0.4.8 历史版本说明](0.4.8/RELEASE_NOTES.md) | 上一公开测试版说明（`versionCode 30`） |
| [版本命名规范](版本命名规范.md) | 版本、构建身份与制品管理 |
| [GitHub 发布检查](GITHUB发布检查清单.md) | 源码、素材与附件核对 |
| [下载分发与 CDN 发布](../../deploy/assistant/CDN发布.md) | APK、模型与版本清单发布流程 |

公开下载和历史版本见 [GitHub Releases](https://github.com/ld0574/SenseField/releases)。APK、校验文件和本机构建记录保存在 `output/releases/<版本>/`，不提交到源码仓库。
