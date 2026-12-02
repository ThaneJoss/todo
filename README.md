# 桌面待办

Windows 10 / 11 x64 本地待办小组件。可以在桌面直接添加、勾选和删除任务，按需切换普通窗口、嵌入桌面或置顶。应用使用 C++17、Win32 和 SQLite。

## 下载

[下载安装程序](https://github.com/ThaneJoss/todo/releases/latest/download/DesktopTodo-Setup-x64.exe) · [下载便携版](https://github.com/ThaneJoss/todo/releases/latest/download/DesktopTodo.exe) · [查看所有版本和 SHA-256 校验值](https://github.com/ThaneJoss/todo/releases)

安装程序为当前用户安装，支持从 Windows 设置中卸载。便携版可直接运行。两种版本共用本机数据库 `%LOCALAPPDATA%\DesktopTodoExample\DesktopTodo\tasks.sqlite3`，卸载程序保留已有待办。

## 使用

- 输入内容后按 Enter 添加任务。点击复选框切换完成状态，选中任务后按 Delete 可删除。
- 拖动标题移动窗口，拖动边缘调整大小。右上角可切换窗口模式。
- 「嵌入桌面」会查找资源管理器的桌面图标列表并关联窗口所有者。桌面结构不可用时，窗口保留先前的模式，并在底部提示。

## 本地构建

在 Windows 上安装 Visual Studio 2022 或更高版本的 C++ 桌面开发工作负载、Windows SDK 和 CMake。首次配置时会下载并校验固定版本的 SQLite 官方源码。在仓库根目录执行：

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

可执行文件位于 `build/Release/DesktopTodo.exe`。离线环境可在配置命令中增加 `-DDESKTOPTODO_SQLITE_ARCHIVE=C:/deps/sqlite-amalgamation-3540100.zip`。构建安装包还需 Inno Setup 6：

```powershell
& "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe" /DAppVersion=1.0.0 packaging/DesktopTodo.iss
```

## 发布

推送 `v主版本.次版本.修订号` 格式的 Git 标签可触发 GitHub Actions 构建、测试，随后将安装程序、便携版和 `SHA256SUMS.txt` 发布到对应的 GitHub Release。
