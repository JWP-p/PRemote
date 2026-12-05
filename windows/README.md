# PRemote 0.1 — Windows x64 + Android

面向 Intel／AMD x86-64 的 64 位 Windows 10 1903 及更新系统、Windows 11，以及 Android 11 及更新系统的 ARM64 手机。Windows 的 N／KN 版本需要安装系统的 Media Feature Pack。Windows 主机不需要 Python、Java 或系统级 Tailscale 客户端；只有使用手机 ADB 工具时才需要 Android Platform Tools。

## 首次使用

1. 保留 `PRemote-x64.exe`、`PRemote-Tools.exe` 和 `ThirdPartyNotices.txt` 在同一目录，运行 `PRemote-x64.exe`。电脑上需已安装并登录官方 Codex 桌面应用。
2. 在 PRemote 窗口登录使用者自己的 Tailscale 私网。手机使用同一私网的一次性、非临时入网密钥；手机已入网时可留空。访问规则需允许手机访问电脑 PRemote 的 `47653/TCP`。
3. 电脑生成配对二维码，安卓 PRemote 扫码，在电脑与手机核对相同的六位数字，再由电脑确认配对。二维码五分钟有效；含入网密钥的二维码不提供复制功能。
4. 配对后在手机完成系统身份验证即可连接。手机可以点按、滚动、输入中文、切换横竖屏，控制侧边栏与标签页、隐藏当前聊天的画中画，并恢复标准窗口尺寸。
5. 电脑端设置可启用登录启动、异常退出恢复、接电防休眠，或暂停远控、解除手机配对。暂停和解除配对也会结束手机工具通道。

新使用者在自己的设备生成密钥并登录、配对。本目录不包含开发者的配对记录、账号、登录令牌、入网密钥、服务器地址、密码或签名私钥。安卓使用独立的通用分发签名。相同包名的开发者自用 APK 若使用另一签名，不能直接覆盖升级；新手机可直接安装，已有安装请先确认需要保留的配对记录。

## Windows 功能适配

| 功能 | Windows 实现 |
| --- | --- |
| 指定 Codex 窗口传屏 | Windows Graphics Capture + D3D11，Media Foundation H.264；不截取整张桌面，也不回退到 PrintWindow。 |
| 窗口识别与恢复 | 官方程序签名校验、HWND、进程启动时间、标题摘要及窗口尺寸；新窗口建立失败会提示，避免转而操作另一聊天。 |
| 点按和文字输入 | Win32 输入、当前窗口与焦点核验；UI Automation 检查编辑控件，多行文本用 Shift＋Enter 换行。 |
| 侧边栏与标签页 | Windows 默认的 Ctrl＋Shift＋S、Ctrl＋Shift＋B。自定义 Codex 快捷键后应保留这两个默认绑定。 |
| 隐藏画中画 | UI Automation 按控件名称查找并调用；仅在当前 Codex 窗口及其拥有的菜单中操作，不使用固定坐标。 |
| 锁屏 | 停止传屏与输入，可请求点亮显示器，在电脑上解锁后恢复；不接管 Windows 登录界面，不保存或代输 Windows 密码。安卓连接 Windows 时隐藏 Mac 自动解锁设置。 |
| 电脑身份保存 | 当前 Windows 账户的 DPAPI；不使用 macOS 钥匙串。 |
| 后台常驻 | 当前用户的 Windows 登录启动项、原生异常退出监护；不依赖 launchd 或管理员权限。 |
| 手机工具本机入口 | 仅当前 Windows 账户可访问的命名管道，拒绝远程客户端；不开放本机 TCP 管理端口。 |

单窗口采集采用微软的 [CreateForWindow 接口](https://learn.microsoft.com/en-us/windows/win32/api/windows.graphics.capture.interop/nf-windows-graphics-capture-interop-igraphicscaptureiteminterop-createforwindow)。窗口快捷键按 [官方 Windows 快捷键表](https://learn.chatgpt.com/docs/reference/commands) 适配。

## 手机工具

在 PowerShell 中进入程序目录后使用 `./PRemote-Tools.exe`。PRemote 主机需在同一个 Windows 账户下运行并已与手机配对。下列工具不要求手机保持远控画面打开。

```powershell
.\PRemote-Tools.exe --help
.\PRemote-Tools.exe status
.\PRemote-Tools.exe pair
.\PRemote-Tools.exe connect
.\PRemote-Tools.exe disconnect
```

无线 ADB 需要手机在可信 Wi-Fi 上开启系统无线调试。先在手机显示配对码，运行 `pair`，在终端输入配对码。`connect` 返回本次连接的本机地址，后续用 `adb -s <地址>` 选择设备。普通无线 ADB 与 PRemote 的端到端设备验证分别授权；连接最长三十分钟，关闭无线调试、暂停主机或解除配对会终止连接。可用 `PREMOTE_ADB` 指定 `adb.exe`，也可安装到标准 Android SDK 路径或加入 PATH。

用已授权的 USB 手机一次性启用后台诊断，之后可拔掉 USB、使用蜂窝网络：

```powershell
.\PRemote-Tools.exe cellular start
.\PRemote-Tools.exe cellular status
.\PRemote-Tools.exe cellular device
.\PRemote-Tools.exe cellular app premote
.\PRemote-Tools.exe cellular logs premote
.\PRemote-Tools.exe cellular stop
```

支持的应用名为 `premote`、`play-services`、`play-store`、`youtube`、`x`、`chatgpt`、`google-framework`。日志查询需要手机授予相应开发权限；权限不足会明确返回。手机可在通知中停止诊断，解除配对也会撤销诊断授权。部分安卓系统需要手动允许 PRemote 自启动和后台活动。

授权手机的「PRemote 手机看屏与点按」无障碍服务后，可以在手机解锁时查看、点按及发送 APK：

```powershell
.\PRemote-Tools.exe phone screen phone.jpg
.\PRemote-Tools.exe phone tap <截图ticket> <X> <Y>
.\PRemote-Tools.exe phone send sample.apk
.\PRemote-Tools.exe phone install <SHA256>
.\PRemote-Tools.exe phone install <SHA256> --retry
.\PRemote-Tools.exe phone apk-status
.\PRemote-Tools.exe phone cancel <SHA256>
```

截图文件不能覆盖现有文件。点按使用最新截图返回的 ticket 和像素坐标；锁屏、窗口变化或过期后需重新截图。APK 最大 256 MiB，安装仍需手机上的系统确认及允许 PRemote 发起安装。`--retry` 用于重建失效的待确认安装请求。

```powershell
.\PRemote-Tools.exe usb-watch enable
.\PRemote-Tools.exe usb-watch status
.\PRemote-Tools.exe usb-watch disable
```

`usb-watch enable` 仅记录当前已授权 USB 手机，之后在这台手机重新接入及 Windows 登录后检查诊断是否需要恢复。它使用当前用户的启动项，不注册系统服务。`disable` 停止后续检查，手机上已经运行的诊断可用 `cellular stop` 或通知停止。

## 构建与检查

`tools/build-windows.sh /absolute/output x64` 从源码生成两个 x86-64 EXE，默认架构为 x64。网络依赖按 `tailnet/go.mod` 和 `go.sum` 固定，构建使用 Go 的 `-trimpath`。安卓通过 `tools/build-tailnet.sh ... android-arm64` 与 `tools/build-android.sh` 构建；签名配置由环境变量提供，私钥不放入分发目录。

源码审查版的检查包括 Windows x86-64 交叉编译、安卓重新编译和签名核验，以及本地模拟协议检查。按要求未在 ARM Windows 虚拟机运行验证，也尚未在 Intel／AMD Windows 实机上验证窗口采集、UI Automation 和输入行为。
