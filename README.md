# 桌面待办

Windows 10 / 11 x64 本地待办小组件。可以在桌面直接添加、勾选和删除任务，按需切换普通窗口、嵌入桌面或置顶。应用使用 C++17、Win32 和 SQLite。

![森林壁纸上的深色透明待办窗口，白字之间可见背景纹理](docs/preview.png)

[查看壁纸在固定窗口下移动的透明效果实录](docs/live-glass.webp)

## 下载

[下载安装程序](https://github.com/ThaneJoss/todo/releases/latest/download/DesktopTodo-Setup-x64.exe) · [下载便携版](https://github.com/ThaneJoss/todo/releases/latest/download/DesktopTodo.exe) · [查看所有版本和 SHA-256 校验值](https://github.com/ThaneJoss/todo/releases)

安装程序为当前用户安装，支持从 Windows 设置中卸载。便携版可直接运行。两种版本共用本机数据库 `%LOCALAPPDATA%\DesktopTodoExample\DesktopTodo\tasks.sqlite3`，卸载程序保留已有待办。

## 使用

- 在底部输入待办，按 Enter 或点击箭头添加。点击行首圆圈切换完成状态，点击文字选中任务。列表支持方向键和空格键。
- 按 Delete 或点击垃圾桶删除选中项。点击「撤销」或按 Ctrl+Z，可以找回刚删除的任务，保留原来的位置和完成状态。
- 拖动标题移动窗口，拖动边缘调整大小。右上角可切换窗口模式。
- 「嵌入桌面」通过资源管理器的桌面图标窗口关联小组件。手动切换失败时，标题下方会显示原因。
- 打开 Windows「设置 → 个性化 → 颜色 → 透明效果」，壁纸和后方窗口就能透过标题、任务列表和输入栏。切换到其他应用时，小组件保持相同的透明度。
- 在「嵌入桌面」模式下，窗口、列表和输入栏的窄边缘会折射后方静态壁纸的纹理。能定位到本机壁纸且边缘处没有其他窗口或桌面图标遮挡时，这个效果会自动启用。普通窗口、置顶和动态壁纸使用实时透明和边缘高光。
- 开启透明效果时，窗口使用深色透明底和白字，文字之间可以看见壁纸。已完成的任务用勾选圆标识，短数字仍显示完整字形。任务多时，可拖动列表右侧的细圆头滑块或用鼠标滚轮浏览。
- 镜缘高光会随指针位置变化。关闭系统动画后高光固定，勾选与进度立即更新。关闭透明效果或启用高对比度时使用实色面板。

预览使用 NPS/C. Bubar 拍摄、列为公有领域的森林照片。[Hoh Rain Forest，国家公园管理局](https://npgallery.nps.gov/AssetDetail/42a056f8-1dd8-b71b-0bd9-1ec7eb496266)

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
