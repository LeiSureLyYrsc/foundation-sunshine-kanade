# Windows 整包：上线前检查

本清单适用于含 Kanade Panel 的 Foundation Sunshine 整包。独立 `sunshine-gui.exe`、绿色的 Panel CI 和 Core CI 都不能代替以下现场检查。

1. **核对输入。** 取同一次成功的 Core `Build and Release` 中的便携 ZIP、Windows 安装器、`SHA256SUMS.txt`、`portable-build-inputs.json`。核对安装器和 ZIP 的 SHA-256，以及清单中的 Core 提交、Panel 提交、版本和运行编号。手动指定 `gui_run_id` 的开发包不作为生产输入。当前 fork 的集成工作流生成未签名候选包；如果部署策略要求 Authenticode，在签名流程可用之前不要安装。
2. **用干净安装做对照。** 在获准的独立 Windows 测试机将便携包解到新目录，确认 `assets/web/index.html` 和 `assets/gui` 下的 GUI、原生插件齐全。以普通用户从包根目录启动 `sunshine.exe`；不要从 GUI 下载缓存启动，不复制旧账号、私钥、配对文件或本地 token，不覆盖在用的实例。
3. **验证 GUI 和关停。** 从主窗口首页以及左侧「概览 → 在线模式 → 串流」中的「在线模式」分别进入同一页。测试配置、应用和设备页面有正常内容。无可信状态源时，应显示不可用或不支持。通过托盘确认关闭 Sunshine 后，检查这一安装的 Core 进程退出、管理监听端口释放。关闭窗口到托盘不是关闭 Core。遇到 `401` 或白屏记录版本、时间、操作和脱敏错误；不要放宽 TLS、DACL 或配对要求。
4. **实测串流。** 用第二台测试机完成原生 PIN、证书再连、应用列表、启动、画面、声音、输入与断开恢复；先测原生 LAN，再测已批准的 Kanade 路径，最后回到 LAN 检查没有回归。没有这组证据，不宣称公网串流或生产上线通过。不要在日志中保留 PIN、凭据或私钥。

失败时保存制品编号、SHA 和脱敏结果并停止推广。保留原安装和备份，用原版本回退；不要从不同包中拼 GUI/DLL 修复。更多细节见[整包验证](foundation-online-validation.md)和[受保护的本地凭据恢复](foundation-local-token-recovery.md)。
