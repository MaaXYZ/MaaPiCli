# MaaPiCli AI 协作指南

## 首要原则：MaaPiCli 只看 PI 协议

**ProjectInterface（PI）是 MaaPiCli 接入项目能力的唯一依据。** MaaFramework、MaaToolkit 或语言绑定发布新接口、Pipeline 增加新动作，都不能作为 CLI 接入的依据。

- 适配前先核对 [PI 协议文档](https://github.com/MaaXYZ/MaaFramework/blob/main/docs/zh_cn/3.3-ProjectInterfaceV2协议.md) 和 [interface.json Schema](https://github.com/MaaXYZ/MaaFramework/blob/main/tools/interface.schema.json)，确认字段、取值、默认行为和用户可选范围。协议缺失或两者不一致时，先说明缺口，暂停该能力的接入。
- **先改 PI，再改 MaaPiCli。** 即使需求明确、新接口符合一贯的接入模式，也必须先提醒用户向 MaaFramework 提交 PI 协议 PR，说明具体场景并同步文档与 Schema。等上游合并、协议明确后再适配。
- **项目声明什么，MaaPiCli 就展示和执行什么。** 交互菜单、命令行参数、保存的配置和 `-d` 直接运行都必须遵守项目声明及 PI 默认值。用户可以在项目正则匹配的窗口中选择，也可以在 PI 允许时选择具体设备。不得为 `Adb` 附加 HarmonyOS、为 `Win32` 附加子桌面，或把 Pipeline 的 `BindTarget` 变成可选的连接方式。

## 贡献

### AI PR 提交规范

- 由 AI 编写或辅助编写的 PR，创建 PR 前必须请用户明确提供本次实际使用的 Agent（AI 编程工具）、模型名称或版本和思考强度（reasoning effort）。若用户已在当前对话中明确提供这三项信息，可直接使用；信息不全时，应等待用户补充后再创建 PR。
- 必须将用户提供的信息填写在 PR 描述的末尾；AI 不得自行判断、推测或补全模型名称等字段。
- 多个 Agent 或模型参与时，应请用户逐一提供对应信息；「未知」或「不适用」也只能按用户明确提供的内容填写。

填写模板（使用用户提供的信息替换占位内容）：

```text
AI 使用信息：
- Agent：<用户提供的 Agent 名称>
- 模型：<用户提供的模型名称或版本>
- 思考强度：<用户提供的思考强度>
```

### 构建和运行测试

如需构建并运行测试，在仓库根目录配置时开启 `MaaPiCli_BUILD_TESTS`，并将 `CMAKE_PREFIX_PATH` 中的占位路径替换为 MaaFramework 和其他依赖的实际安装前缀。

```bash
cmake -S . -B build \
  -DCMAKE_PREFIX_PATH="/path/to/maafw-prefix;/path/to/dependency-prefix" \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DMaaPiCli_BUILD_TESTS=ON
cmake --build build --config RelWithDebInfo -j 16
ctest --test-dir build -C RelWithDebInfo --output-on-failure
```
