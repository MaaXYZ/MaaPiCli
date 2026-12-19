# MaaPiCli

MaaFramework 官方提供的命令行 ProjectInterface Client，用于通过终端交互加载 `interface.json`、配置任务并运行。

## 获取

从 [MaaPiCli Releases](https://github.com/MaaXYZ/MaaPiCli/releases) 下载对应平台的 `MAA-MaaPiCli-<os>-<arch>-<version>.zip`。

## 快速开始

将 MaaPiCli 及其运行库放入包含 `interface.json` 的项目目录，然后在终端启动：

```bash
# 首次运行：交互式配置并运行任务
./MaaPiCli

# 使用已保存的配置直接运行
./MaaPiCli -d
```

Windows 下使用 `MaaPiCli.exe`。程序以 MaaFramework 运行库所在目录作为项目资源和用户数据目录，而不是以终端当前工作目录为准；通常该目录也是可执行文件所在的项目目录。用户配置保存在该目录下的 `config/maa_pi_config.json`。首次使用时请先通过交互模式完成配置，再使用 `-d`。

## 更新当前项目

在主菜单选择 `Update management`，可以检查版本、更改频道和下载源、配置或清除 MirrorChyan CDK、关闭启动检查和查看备份。交互启动默认每 24 小时后台检查一次，发现新版本后由用户确认安装。`-d` 不检查更新。

```bash
./MaaPiCli --check-update
./MaaPiCli --check-cdk
./MaaPiCli --update
./MaaPiCli --update --channel beta --source github
./MaaPiCli --update --yes
./MaaPiCli --no-update-check
```

项目声明 MirrorChyan RID 和多平台标记时，启动检查、手动检查和配置 CDK 后的版本检查都会优先免 CDK 查询 MirrorChyan，查询失败才回退 GitHub。选择下载源不会改变查询顺序。频道可选 `stable`（默认）、`beta` 和 `alpha`。命令行选项只影响本次执行，更新命令与 `-d` 互斥。

| 下载源 | 下载行为 |
| --- | --- |
| `auto` | 项目支持 MirrorChyan 且已有 CDK 时优先使用镜像，否则使用 GitHub。网络、服务、授权或资源不可用时，自动切换到另一可用来源一次。 |
| `github` | 仅从 GitHub 下载已确认版本的发布包。 |
| `mirrorchyan` | 仅从 MirrorChyan 下载。缺少 CDK 时，可在交互模式下输入。 |

自动换源始终锁定已确认的版本，不会要求用户临时提供 CDK，也不会改变下载偏好。取消下载、磁盘写入失败、缺少 SHA-256 或校验不通过时，更新立即停止。更新偏好保存在 `config/maa_pi_update.json`。

### MirrorChyan CDK

在 `Update management` 中选择 `Configure MirrorChyan CDK`，通过隐藏输入设置密钥。选择 `Use for this session only` 可在当前进程内重复使用，退出后失效，已保存的密钥保持不变。选择 `Save securely` 会通过系统凭据存储或本地加密机制保存。读取时依次使用本次输入的临时密钥、环境变量 `MAAPICLI_MIRRORCHYAN_CDK`、已加密保存的密钥。配置后的免 CDK 版本检查不会验证密钥。

通过 MirrorChyan 下载时，客户端直接使用授权响应显示本地到期时间及剩余完整天数，不额外请求。缺少到期信息时显示 `Unknown`。启动时不查询有效期，也不缓存到期时间。

**手动查询可能消耗一次当日下载额度。** 执行 `--check-cdk` 并确认后，客户端仅查询当前项目的 MirrorChyan 授权信息，不下载文件。没有已配置的密钥时，可以在终端隐藏输入，仅用于这次查询。脚本可用 `--check-cdk --yes` 跳过确认，须提前提供凭据。查询成功返回 `0`，取消、查询失败、密钥无效或过期返回 `1`。此命令与 `-d`、`--update`、`--check-update`、`--source` 互斥。

### 安装与恢复

**请把项目放在独立目录内。** 更新会替换整个项目目录，包括随包提供的客户端和 MaaFramework。仅 `config/`、`debug/` 自动迁移，其他个人文件保留在相邻的 `.maapicli-update/<安装标识>/backup/` 中。更新前请退出其他实例，在 Windows 上建议从项目的上级目录启动命令，避免终端占用安装目录。

命令行 `--update --yes` 允许无人值守安装。退出码 `10` 表示已交接给外部更新器，请使用输出中的辅助程序路径和事务号运行 `MaaPiCliUpdater --wait <事务号>`，返回 `0` 才表示安装已完成。未发生安装的正常检查返回 `0`。若更新中断，请关闭所有实例，在对应的外部工作目录运行 `MaaPiCliUpdater --recover`，保留 `state.json`、`update.log` 和备份以便排查。

项目作者需要在 `interface.json` 中声明名称、版本和实际发布当前项目整包的渠道，随包提供与客户端同目录的 `MaaPiCliUpdater`（Windows 下带 `.exe`）。请保持入口文件名一致，提供 ZIP 或 tar.gz 整包及 SHA-256。有关平台命名和待上游确认的迁移字段，请参阅[项目更新器设计稿](https://github.com/MaaXYZ/MaaPiCli/issues/67)。

## 本地编译

仓库根目录的 `maafw-version.txt` 锁定本版本 MaaPiCli 使用的 MaaFramework release tag。fork、历史 tag 或 release 包中都带有这个文件，可以直接确认应使用的 runtime 版本。

从 MaaFramework v6.0.0 起，Agent 通信协议升级到版本 9；项目的 Agent 服务端也需要使用兼容协议 9 的 MaaFramework，才能与 MaaPiCli 连接。

编译需要 CMake 3.28 或更新版本、支持 C++20 的编译器，以及 Boost（system、regex）和 OpenCV（core、imgproc、imgcodecs）的开发包。Linux 还需要安装 `libssl-dev` 或发行版等价的 OpenSSL 开发包。

默认构建更新器还需要 meojson、支持 HTTPS 的 libcurl 7.85+、libarchive 和 zlib。MSVC 构建请提供静态 libarchive。可用 `-DMaaPiCli_BUILD_UPDATER=OFF` 关闭更新功能。单独构建 Core 不引入网络和解压依赖。

先查看 `maafw-version.txt`，从 [MaaFramework Releases](https://github.com/MaaXYZ/MaaFramework/releases) 下载对应版本的 `MAA-<os>-<arch>-<version>.zip`。解压后将其目录和其他依赖的安装前缀传入 `CMAKE_PREFIX_PATH`：

```bash
cat maafw-version.txt
cmake -S . -B build \
  -DCMAKE_PREFIX_PATH="/path/to/maafw-prefix;/path/to/dependency-prefix" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --config RelWithDebInfo -j 16
```

## PI 协议支持

下表列出当前支持的协议能力及其限制。Agent 通过 `PI_INTERFACE_VERSION` 声明协议扩展能力。

| 协议能力 | MaaPiCli 状态 |
|----------|--------------|
| 基础协议：项目信息、controller、resource、task、select/input/switch option、多资源加载与 pipeline override | ✅ 支持 |
| `controller.attach_resource_path` 附加资源；`import` 拆分导入 PI 片段 | ✅ 支持 |
| `checkbox` 多选；`option.controller/resource` 适用范围；全局、resource 级、controller 级 option；多级 option；`preset`；`import` 导入 preset；`focus.display` 渠道声明 | ⚠️ 部分支持：option 与 preset 可用；focus 模板已处理，`log` 写入日志，其他展示渠道降级为带渠道标签的控制台输出 |
| option 及其子 option 的 controller/resource 适用性过滤 | ✅ 支持 |
| 顶层 `group` 分组声明与 `task.group`；`import` 导入 group | ✅ 支持 |
| Agent 子进程 `PI_*` 环境变量：Client/UI 版本、语言、项目版本、当前 controller/resource 等 | ✅ 支持 |
| `resource.hash` 资源完整性校验；校验发生在 `resource.path` 加载后、`attach_resource_path` 加载前 | ✅ 支持 |
| `pretask` 在 Controller 启动前执行自定义程序；可把 option 当前值序列化为最后一个参数；`import` 导入 pretask | ✅ 支持 |
| `setting` 任务设置页 UI 声明；`hotkey` 快捷键 option；`import` 导入 `global_option` 与 `setting` | ⚠️ 部分支持：导入的 `global_option` 会合并并生效；`setting` 会解析与合并但不渲染；`hotkey` 通过文本输入组合键并映射虚拟按键码 |
| `pretask.controller/resource` 适用范围过滤 | ✅ 支持 |
| `telemetry.sentry` 匿名遥测配置：DSN、tracing、事务采样率、环境标签 | ❌ 未实现，不读取和上报遥测 |
| `focus` 模板对象的 `trace` 字段，按回调消息控制节点结果遥测 | ❌ 不集成遥测，忽略 `trace`；focus 消息展示已支持 |
| `telemetry.sentry.failure_attachments_sample_rate` 失败诊断附件采样率 | ❌ 未实现 |
| `input.inputs[].password` 标记密码/密钥输入；要求掩码显示、配置加密存储、日志/遥测脱敏、pretask 传参时内存中解密 | ✅ 支持：CLI 隐藏输入并掩码展示；Windows 使用 DPAPI、macOS 使用 Keychain、Linux 使用 AES-GCM 加密配置；pretask 与 pipeline 使用内存明文 |
| `checkbox` 的 `min_count` / `max_count`，限制可选和必选数量 | ✅ 支持：解析配置约束，在交互中阻止超出上限；已保存数量不足时要求补选，数量超限时清理选择 |
| `welcome` 支持非空字符串数组，按声明顺序展示多条公告，完整顺序或内容更新后重新展示 | ✅ 支持：兼容旧字符串写法；持久化公告声明与解析后的内容快照 |
| `preset.pretask` 设置预任务勾选状态与选项值 | ✅ 支持：预设声明时按其列表重设勾选项与配置值；未声明时保留现有预任务设置 |
| `preset.controller` 限制预设适用的控制器 | ✅ 支持：隐藏不适用于当前控制器的预设；未声明或空列表时不限制 |
| `input.inputs[].input_type` 指定 `text` / `file` / `directory` 编辑控件 | ⚠️ 降级支持：文件和目录显示路径提示，使用文本输入；保留默认值、正则校验和 `pipeline_type` 转换，不要求路径存在，不做分隔符转换或 `~` 展开 |
| `PI_USER_DATA_DIR` 指定 Client 与 Agent 共用的用户数据目录 | ✅ 支持：向每个 Agent 传入加载配置时确定的用户数据目录绝对路径；与 Agent 的资源工作目录分别处理 |

包含尚未支持字段的配置通常仍可被解析并加载其既有功能；具体支持情况见上表。

`hotkey` 使用文本输入（如 `Ctrl+Alt+F1`），不直接捕获物理按键事件。配置与预设保存人类可读的组合键字符串，前置任务也接收字符串；生成任务的 `pipeline_override` 时，按当前控制器转换为整数键码：Win32/Win32ChildSession/Browser/Gamepad/Custom 使用 Win32 VK，Linux 默认使用 evdev（启用 `use_win32_vk_code` 时使用 VK），Adb/IOS 使用 Android 键码，HarmonyOS 只支持单个 Android 按键，MacOS/PlayCover 使用 macOS 虚拟键码。支持 `{名称}`、`{名称}.primary`、`{名称}.modifier1`、`{名称}.modifier2`；组合最多包含两个修饰键。非法预设和无法解析的自动默认值会被拒绝；运行时无法解析组合或缺少覆盖模板引用的修饰键时，阻止生成任务。仅支持客户端键码表收录的按键，不支持任意键名。

focus 支持字符串模板及对象模板的 `content` / `display`，并从通知详情替换占位符。消息中的换行和制表符会保留，终端控制序列会被移除。`log` 写入带 `[focus:log]` 标签的运行日志；其他渠道写入带 `[focus:渠道]` 标签的控制台消息。`modal` 同样降级为输出，不能阻塞流水线；`trace` 不产生遥测上报。

## 推理运行环境

MaaFramework 支持 WebGPU 推理后端；官方依赖包不再提供 CoreML。MaaPiCli 使用框架默认的 `Auto` 后端选择：依次尝试 DirectML、WebGPU，最后回退 CPU。该顺序在 Windows 上同样适用。官方 MaaDeps Windows x86_64 / aarch64 依赖包编译启用了 DirectML 和 WebGPU；使用这些包时，`Auto` 优先选择 DirectML。macOS 和 Linux 可使用 WebGPU。

部署时请保留发行包中的 ONNX Runtime、WebGPU Dawn 及其他运行库。显式选择推理后端或设备的 CLI 配置目前尚未提供。

## 自定义控制器

项目可在 `interface.json` 中声明 `{"name":"Device","type":"Custom","custom":{"library":"controllers/libdevice.so","config":{"port":"/dev/ttyUSB0"}}}`。
将 `library` 写为相对于入口 `interface.json` 的动态库路径，并随包提供与宿主平台及架构匹配的文件。可省略 `config`，此时动态库收到空 JSON 对象。
选择控制器和预览配置只读取声明；运行任务时，MaaPiCli 加载选定项目的动态库，以当前进程的权限执行其代码。请仅运行来源可信的项目。

## 控制器与设备选择

MaaPiCli 按 `interface.json` 的控制器声明和 PI 默认值运行。交互模式和 `-d` 使用相同规则。旧配置中额外保存的连接方式、截图和输入选项会被忽略。

`Adb` 支持自动发现设备或手动输入 ADB 路径和地址，截图和输入方式由框架自动识别。原先使用 HDC 的配置需要重新选择 ADB 设备。

`HarmonyOS` 通过 MaaToolkit 枚举 HDC 设备，选择后将 `hdc_path` 和 `hdc_serial` 保存在本机配置的 `harmonyos` 字段。截图和输入使用框架默认值。

`Browser` 默认为 Attach 和 Mouse。Attach 与 Endpoint 按项目的 URL、标题正则筛选页面，重连前再次匹配。项目没有指定 Endpoint 地址时由用户输入。Launch 使用项目声明的 URL、窗口大小和无头模式，用户可在本机指定浏览器程序和用户数据目录。

## 取消运行

节点取消时只显示匹配的 `Node.*.Cancelled` 提示，未配置时跳过。

前置脚本运行完毕后，按 Ctrl+C 可取消本次启动或正在执行及排队的任务。启动期间，CLI 会等当前控制器、资源或 Agent 的调用返回，然后停止启动并清理已取得的资源。任务执行期间会先请求停止任务，再关闭控制器。Ctrl+C 的退出码为 `130`。POSIX 上也可发送 SIGTERM，退出码为 `143`。

## Linux 控制器

MaaPiCli 支持解析 ProjectInterface 的 `controller.linux` 配置，创建 `MaaLinuxControllerCreate` 控制器，并支持 `controller.display_expand` 截图缩放。

项目可在 `controller.linux` 中组合以下截图和输入方式。

| 能力 | 配置值 | 说明 |
|------|--------|------|
| 截图 | `Wlr` | 需要 Wayland socket 与合成器的 `wlr-screencopy-unstable-v1` 支持 |
| 截图 | `Weston` | 本机选择 Weston 合成器，保存到 `linux.weston_socket_path`。Wlr 输入共用这个 socket |
| 截图 | `ExtImage` | 使用 Wayland 合成器的 `ext-image-copy-capture-v1` 协议 |
| 截图 | `PipeWire` | `pipewire_source: Gamescope` 自动发现 gamescope 节点；`Portal` 通过 xdg-desktop-portal 打开 ScreenCast 流 |
| 输入 | `Wlr` | 需要 wlroots 虚拟键盘和虚拟指针协议 |
| 输入 | `UInput` | 需要访问 `/dev/uinput`，会提示输入绝对坐标范围的宽度和高度 |
| 输入 | `Libei` | 需要 EIS socket，会提示输入其路径；文本输入需要系统 libei 支持文本输入 |

项目指定 `Wlr` 或 `ExtImage` 截图，或指定 `Wlr` 输入且截图方式不是 `Weston` 时，须在 `controller.linux.wlr_socket_path` 提供 Wayland socket 路径。

`controller.linux.use_win32_vk_code` 可把 Win32 Virtual-Key 键码转换为 Linux evdev 键码。Linux 运行环境仍需按 MaaFramework 文档准备 Wayland、PipeWire、Portal、libei 或 uinput 相关权限和服务。

## Win32 和 Gamepad 控制器

`Win32` 默认在连接前必须找到符合项目 `class_regex` 和 `window_regex` 的窗口。匹配多个窗口时，由用户选择其中一个。声明 `win32.deferred_binding: true` 时跳过选窗，以空句柄连接，Pipeline 可通过 `StartApp` 和 `BindTarget` 启动并绑定窗口。该声明与两个窗口正则互斥。两种方式都可在运行中切换目标。

`Win32ChildSession` 仅限 Windows。连接时按系统提示授权，随包的 Provider 控制整个子桌面，连接串仅用于本次会话。

`Gamepad` 使用项目的 `gamepad_type`，省略时默认为 `Xbox360`。仅在项目声明窗口正则时选择截图窗口。

## macOS 控制器

在 Apple 芯片 Mac 上，项目可为直接在 macOS 上运行的原生 iOS 应用配置实验性的手势输入，无需 PlayCover。请在 `interface.json` 的 `controller` 数组中声明 `MacOS` 控制器，并将其 `macos.input` 设为 `Gesture`。

```json
{"name":"Native iOS App","type":"MacOS","macos":{"input":"Gesture"}}
```

项目通过 `macos.input` 指定输入方式，省略时默认为 `GlobalEvent`。

请授予辅助功能权限及截图所需的屏幕录制权限。手势仅支持单触点（`contact=0`），`MultiSwipe` 只能包含一条路径，不支持 `Scroll` 或仅悬停移动（`only_hover: true`）。该模式依赖 macOS 私有 API，滑动表现和系统兼容性可能变化。详见 [MaaFramework 控制方式说明](https://github.com/MaaXYZ/MaaFramework/blob/v6.1.0-beta.2/docs/zh_cn/2.4-%E6%8E%A7%E5%88%B6%E6%96%B9%E5%BC%8F%E8%AF%B4%E6%98%8E.md#macos-input)。

MaaPiCli 在所选 `pretask` 执行完成后检查已保存的窗口 ID 和当前窗口标题。ID 失效或标题不匹配时，重新列出符合项目 `macos.title_regex` 的窗口。省略正则时匹配所有窗口，包括空标题窗口。选择失败会保留原配置。

如果 pretask 负责启动应用或重建窗口，应等待窗口准备就绪后退出。

## iOS 控制器

需要使用包含 iOS 控制器的 MaaFramework SDK 与运行库，并安装 xdb Server 1.6.0 或更新版本。安装步骤见 [XDeviceBridge 文档](https://github.com/scrctl/XDeviceBridge/blob/main/docs/INSTALL_zh.md)。
先用 xdb 完成设备配对和 DDI 准备：

```bash
xdb pair --wifi
xdb devices -l
xdb -s '<UDID>' ddi prepare --wifi auto
```

在项目的 `interface.json` 中声明 `"type": "IOS"`，运行 MaaPiCli 后选择该控制器。
项目指定 `ios.udid` 时直接使用该设备。省略时，可选择已发现的设备或输入 UDID，选择结果保存在 `config/maa_pi_config.json`。连接方式、截图方式及 `ios.config` 由项目指定。配对凭据与 DDI 由 xdb 管理。

```json
{
    "name": "iOS",
    "type": "IOS",
    "ios": {
        "udid": "<UDID>",
        "connection": "WiFi",
        "config": { "wifi_address": "auto" },
        "screencap": "Stream|ScreenshotService"
    }
}
```

`connection` 默认为 `Auto`，未配置 `config.wifi_address` 时优先 USB。`WiFi` 模式下地址留空或填 `"auto"` 均使用 Wi-Fi 自动发现，`USB` 模式忽略 Wi-Fi 地址。省略 `screencap` 时默认允许两种截图方式。
完整字段说明见 [MaaFramework iOS 控制方式](https://github.com/MaaXYZ/MaaFramework/blob/main/docs/zh_cn/2.4-%E6%8E%A7%E5%88%B6%E6%96%B9%E5%BC%8F%E8%AF%B4%E6%98%8E.md#ios)。

## CLI 局限性

以下 PI 协议功能由于终端环境的固有限制，无法实现或仅提供降级支持：

### 无法实现

| 功能 | 涉及字段 | 原因 |
|------|----------|------|
| 图标显示 | 所有层级的 `icon` 字段（项目、控制器、资源、任务、选项、case、分组、预设） | CLI 无法显示图片 |
| Markdown 渲染 | `contact`、`license`、`welcome`、`description` 等支持 Markdown 的文本字段 | CLI 以纯文本原样输出，不渲染 Markdown 语法 |
| focus 通知渠道 | `focus.display` 的 `toast`、`notification`、`dialog`、`modal` 渠道 | CLI 不具备 toast/系统通知/弹窗能力；消息降级为控制台输出，`modal` 不阻塞流水线 |
| 分组折叠 | `group.default_expand` | CLI 无折叠/展开概念，始终平铺显示 |

### 降级实现

| 功能 | 协议行为 | CLI 实际行为 |
|------|----------|-------------|
| `focus` 回调消息 | Client 注册回调，按 `display` 渠道分发模板消息 | 已注册回调并替换模板占位符；`log` 写入运行日志，其他渠道降级为控制台输出，均带渠道标签 |
| `group.description` | 显示分组的详细描述 | 仅显示分组名称/label |
| task 禁用态显示 | 不满足 resource/controller 约束的 task 灰显 | 直接过滤不显示 |
| option 禁用态显示 | 不满足约束的 option 灰显 | 直接跳过不提示 |
| `setting` / `hotkey` | 渲染设置页分区；捕获快捷键并映射虚拟按键码 | `setting` 解析并合并但不渲染；`hotkey` 用文本输入组合键，按当前控制器校验并映射键码 |
| `input_type: file/directory` | 系统文件/目录选择对话框及可编辑路径 | 终端文本输入并显示路径提示，路径字符串原样保存与传递 |
| `telemetry` 与 `focus.trace` | 经用户授权后向 Sentry 上报崩溃、任务与指定节点结果 | 不集成遥测 |
