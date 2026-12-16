# NestZip 更新组件

这里保存 [JX3DPS](https://github.com/Nowaterisenough/JX3DPS) 的 Qt 更新组件快照，许可见 [JX3DPS-MIT.txt](../../licenses/JX3DPS-MIT.txt)。构建时无需联网获取 JX3DPS，也无需相邻的工作区。共享代码和项目适配分开维护。

## 同步和验证

在 7ZipContext 根目录运行以下命令。第一条只比较内容并列出差异。需要同步时在命令末尾添加 `--write`，只覆盖所列 12 个文件，保留宿主实现和本文档。

```sh
python3 scripts/ci/Sync-UpdateComponents.py ../jx3dps
cmake -S components/updates -B build/component -DCMAKE_BUILD_TYPE=Release
cmake --build build/component --config Release
ctest --test-dir build/component -C Release --output-on-failure
python3 tests/ReleaseNotesTests.py
```

- [ReleaseFeed](github_feed.cpp) 提供结构化历史、旧版 Markdown 兼容、缓存、版本范围和渠道时间计算。版本必须符合本项目的三段式版本规则。
- [ReleaseWidgets](notes_dialog.cpp) 负责跨版本合并展示、版本菜单、折叠、重试和操作确认。界面只展示纯文本。
- [UpdateManager](../../src/ui/UpdateManager.cpp) 沿用本项目的仓库白名单、严格重定向、流式写入、GitHub 附件 API 重试及 MSI 版本限制。复用通用组件的会话状态和缓存校验。日志不能改变目标安装包、校验值或执行命令。
- [ArchiveWindow](../../src/ui/ArchiveWindow.cpp) 将同一个更新管理器连接到主窗口和快捷面板。[ArchiveController](../../src/ui/ArchiveController.cpp) 在执行安装前复查任务状态。Windows 当前用户版和便携版使用 ZIP 更新和回滚脚本。macOS 由应用内的更新程序挂载映像并交换应用，启动检查失败时恢复原版。

## 日志发布

[build_notes.py](../../tools/release/build_notes.py) 用共享的 [notes_feed.py](../../tools/release/notes_feed.py) 按项目提交规范生成 `changelog.json` 和 `release-notes.md`。版本边界选用当前提交主线上的已发布标签，跳过预发布、未发布标签和版本号空档。GitHub 发布任务从 Releases API 获取正式版标签。构建环境具有 Git 历史和 Python 3 时还会按本地合并标签生成内置副本，支持首次离线查看。

JSON 根对象使用 `schema: 1` 和 `releases` 数组。每个版本包含 `version`、`previous`、`changes`，每个条目包含 `type`、`scope`、`title`、`breaking`。保留目标版本及最多 100 个较早版本。安装包说明独立保留在发行页。

查看待安装版时会先读取缓存或请求目标版本的日志附件。缺少附件时，按页读取 GitHub Releases，过滤安装说明。在“设置 → 关于”可重试失败的请求。查看已安装版本优先使用匹配的缓存和内置副本。
