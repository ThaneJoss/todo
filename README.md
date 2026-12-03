# 桌面待办

Windows 10 / 11 x64 本地待办小组件。可以在桌面直接添加、勾选和删除任务，按需切换普通窗口、嵌入桌面或置顶。应用使用 C++17、Win32 和 SQLite。

![森林壁纸上的桌面待办，未完成任务列在已折叠的「已完成」分组上方](docs/preview.png)

[查看展开、折叠已完成任务及移动壁纸的实录](docs/live-glass.webp)

## 下载

[下载安装程序](https://github.com/ThaneJoss/todo/releases/latest/download/DesktopTodo-Setup-x64.exe) · [下载便携版](https://github.com/ThaneJoss/todo/releases/latest/download/DesktopTodo.exe) · [查看所有版本和 SHA-256 校验值](https://github.com/ThaneJoss/todo/releases)

安装程序为当前用户安装，支持从 Windows 设置中卸载。便携版可直接运行。两种版本共用本机数据库 `%LOCALAPPDATA%\DesktopTodoExample\DesktopTodo\tasks.sqlite3`，卸载程序保留已有待办。

## 使用

- 在底部输入待办，按 Enter 或点击箭头添加。未完成任务排在前面。点击行首圆圈即可完成任务，也可以用方向键选中任务，按空格切换完成状态。任务较多时，用鼠标滚轮或右侧滑块浏览。
- 「已完成」分组默认收起。点击分组行可展开或折叠，下次启动时会记住你的选择。展开后，点击任务的勾选圆可将它移回未完成列表。
- 点击任务文字选中该项，按 Delete 或点击垃圾桶删除。点击「撤销」或按 Ctrl+Z 可恢复刚删除的任务。
- 拖动窗口顶部的空白区域移动小组件，拖动边缘调整大小。在顶部空白处或列表中任务下方的空白处单击右键，可选择「普通窗口」「嵌入桌面」或「置顶」。
- 打开 Windows「设置 → 个性化 → 颜色 → 透明效果」后，窗口显示为深色半透明玻璃，任务以白字显示。关闭透明效果或启用高对比度时，窗口使用实色面板。
- 玻璃外缘会随背景变化，能看到经过边缘的纹理弯折。外缘从窗口外侧紧邻、且与窗口下方属于同一背景的区域取样。嵌入桌面且能识别静态壁纸时，列表和输入区的内缘也会按壁纸的实际位置折射。遇到纯色背景或无法取样时，边缘直接透出背景。

预览使用 NPS/C. Bubar 拍摄、列为公有领域的森林照片。[Hoh Rain Forest，国家公园管理局](https://npgallery.nps.gov/AssetDetail/42a056f8-1dd8-b71b-0bd9-1ec7eb496266)

## 官网与 API

官网使用同一个 Cloudflare Worker。[介绍页](https://todo.thanejoss.com/) 提供 Windows 下载和操作实录。[API v1 入口](https://todo.thanejoss.com/api/v1) 支持 GET 和 HEAD。GET 返回 `{"name":"todo","version":"v1"}`。目前桌面端仍将待办保存在本机。

在 Cloudflare 的 Workers Builds 中连接本仓库，项目名填 `todo`，生产分支选 `main`，根目录使用仓库根目录，构建命令留空，部署命令使用默认的 `npx wrangler deploy`。[Wrangler 配置](wrangler.jsonc) 声明了自定义域名 `todo.thanejoss.com`，部署账户需管理 `thanejoss.com` 区域。官网文件位于 [web/public](web/public)，API 处理代码位于 [web/worker.js](web/worker.js)。

本地预览使用 Node.js 24，在仓库根目录执行：

```sh
npm ci
npm run dev
```

## 本地构建

在 Windows 上安装 Visual Studio 2022 或更高版本的 C++ 桌面开发工作负载、Windows SDK 和 CMake。首次配置时会下载并校验固定版本的 SQLite 官方源码。在仓库根目录执行：

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

可执行文件位于 `build/Release/DesktopTodo.exe`。离线环境可在配置命令中增加 `-DDESKTOPTODO_SQLITE_ARCHIVE=C:/deps/sqlite-amalgamation-3540100.zip`。构建安装包还需 Inno Setup 6：

```powershell
& "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" packaging/DesktopTodo.iss
```

## 发布

推送到 `main` 后，GitHub Actions 自动运行共享 CI 和 Windows 测试，再将安装包、便携版和 SHA-256 校验文件发布到 GitHub Releases。上方下载链接始终指向最新发布。

发布标签采用 `v1.MM.DD.times`。月、日按北京时间补齐两位，`times` 取 GitHub Latest Release 的累计编号加一，跨日延续。旧标签 `build-15` 在 12 月 3 日发布下一版时接为 `v1.12.03.16`。失败的构建和未发布的草稿不占号。
