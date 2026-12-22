# 1.0.0 服务端原地更新（接入能力商店 `/v1/store/`）

听野 `1.0.0` 在现有 FastAPI 助手网关上直接扩展了**能力商店、投稿自动门禁、匿名心愿单与误报反馈接口（`/v1/store/`）**，无需新增数据库服务或独立进程。

## 1. 原地更新源码并重启

现有 `/data/wwwroot/sf/` 部署继续保留 `/etc/sensefield-assistant/gateway.json`、`.venv/`、`deploy/assistant/runtime/` 与 `game-models/`：

```sh
cd /data/wwwroot/sf
bash deploy/assistant/start.sh stop
git pull --ff-only   # 或解压新的完整更新包覆盖源码
bash deploy/assistant/start.sh start
```

启动脚本 `deploy/assistant/start.py` 默认将能力商店数据目录设为 `deploy/assistant/runtime/sfpack-store`（仅服务用户可读写），并沿用当前公开访问策略；不会修改或覆盖私有 `gateway.json`、已有 `game-models/` 或配额库 `public-quota.sqlite3`。

如需在服务端开启创作者投稿与管理员审核令牌，可在私有 `gateway.json` 中可选追加：

- `ASSISTANT_GATEWAY_STORE_CREATOR_TOKENS`：逗号分隔的创作者投稿令牌
- `ASSISTANT_GATEWAY_STORE_ADMIN_TOKENS`：逗号分隔的管理员审核/下架令牌
- `ASSISTANT_GATEWAY_STORE_DIR`：自定义能力商店持久化目录（可选）

## 2. 增量配置 Nginx `/v1/store/` 路由

将 [nginx.store.location.conf](../../../deploy/assistant/nginx.store.location.conf) 中的 `location` 片段合并到现有 `sf.888413.xyz` HTTPS 站点（同时阻止静态暴露 `/sfpack-store/`），检查并重载：

```sh
nginx -t && nginx -s reload
```

## 3. 连通性验证

```sh
curl -fsS http://127.0.0.1:18765/health
curl -fsS http://127.0.0.1:18765/v1/store/catalog
curl -fsS https://sf.888413.xyz/v1/store/catalog
```

预期返回 `schema_version: 1` 与 `packs` 数组；私有游戏模型仍仅通过 `/v1/game-models/` 短期凭证分发，不放入公开仓库或公开静态目录。
