# MaaPiCli AI 协作指南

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
