# FrameRai

个人离线使用的 Windows 视频剪辑工具，采用 C++20、Qt 6 Widgets、MLT、FFmpeg 和 CMake。优先解决导入、编辑预览、范围操作与输出质量问题，不引入账号、服务器或数据库。

目前处于一阶段原型收尾，实际剪辑体验仍待用户复验。界面和可执行文件暂沿用 LocalCut / localcut.exe 名称。

## 从这里开始

- [当前规划](docs/规划.md)：已实现能力、限制与下一步。
- [运行与验证](docs/一阶段/运行与验证.md)：启动、试用和测试入口。
- [开发环境](docs/开发环境.md)：首次准备本地依赖。
- [文档导航](docs/README.md)：当前指南和历史证据。
- [Git 管理](docs/Git管理.md)、[协作约定](AGENTS.md)。

## 构建和启动

依赖准备完成后，在项目根目录执行；PowerShell 5.1 与 7 均有验证记录。

```powershell
.\scripts\Build-Prototype.ps1 -BuildDirectory .deps/build/prototype-direct
.\scripts\Run-Prototype.ps1 -BuildDirectory .deps/build/prototype-direct
```

构建、启动、测试使用同一个构建目录；脚本默认目录为 .deps/build/prototype。不要用未重新构建的旧程序判断新功能。

## 目录用途

- app/model：工程数据、编辑规则、撤销与序列化。
- app/media：素材探测；app/engine：预览、合成、截图和导出。
- app/ui：桌面界面与时间线；app/tests：自动验证。
- scripts：依赖准备、构建、启动和测试脚本。
- dependencies：版本管理中的依赖清单、配置与补丁。
- tools：独立依赖验证程序；docs：规划、指南与验证记录。
- .deps：本地依赖、构建缓存、测试素材和执行日志，不提交。
- data、local、media、exports、cache：私人素材、个人工程、输出或缓存，不提交。已有文件保留原位。

工程保存素材引用，Git 不备份私人媒体。NAS 备份留待大后期。
