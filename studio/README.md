# 听野 Web 零代码训练工坊（MVP）

纯前端静态工坊（Vite + TypeScript），用于让低视力玩家家属、热心玩家与开发者在不消耗服务器 GPU 算力的前提下，为更多安卓游戏制作 `.sfpack` v1 能力包。

## 核心特点

- **原始截图不出浏览器**：固定 ROI 状态／图标监测使用与原生 C++ `sf_extract_roi_descriptor` 逐位一致的 8×8 亮度＋4×4 色度＋64 位 dHash 描述子，在浏览器本地数毫秒编译完成。
- **免费 GPU 混合路线**：需要目标检测（YOLOX-ncnn）时，一键导出配方与魔搭 ModelScope / Google Colab 免费 GPU 笔记本，训完转换回传即可。
- **实时沙盒安全检查**：内置与 Android 端一致的纯沙盒 Lua 静态检查与只读措辞守卫，禁止 `io` / `os` / `package` / `debug` / `coroutine` 与任何代打类词组。
- **直出标准 `.sfpack`**：在浏览器内计算每个文件的 SHA-256 并打包成标准 ZIP，传入手机后在听野 App 的「能力商店 → 导入本地自测包」即可实测。

## 本地运行与测试

需要 Node.js 22.12+：

```sh
cd studio
npm install
npm run dev
```

测试与构建：

```sh
npm test
npm run build
```
