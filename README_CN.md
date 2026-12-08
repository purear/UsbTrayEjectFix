# UsbTrayEjectFix

[English](README.md) | **简体中文**

> 修复 Windows 10 / 11 中一个极其顽固的系统 Bug：**空 U 盘、无任何进程占用、资源管理器右键盘符可以正常“弹出”，但右下角系统托盘“安全删除硬件并弹出媒体”右键永远报错“设备正在使用中 / 卷正在占用中”**。

纯原生 64 位 C 语言编写的 `explorer.exe` 进程内 COM 代理 DLL：
- **零常驻后台进程**、**零轮询脚本**、**零外部依赖**（不依赖 PowerShell / .NET / 第三方托盘替代软件）
- **不修改任何系统原版文件**（不篡改 `stobject.dll`，完全兼容 Windows 更新）
- **重启 / 重启资源管理器自动生效**，点击原生右下角托盘弹出即可**彻底移除盘符 + 卸载隐藏分区 + USB 设备断电 + 托盘图标消失**

---

## 问题背景与根因分析

很多 Windows 10 / 11（尤其是 Windows 11 24H2）用户遇到过这个诡异现象：

1. U 盘没有任何程序访问，全系统句柄扫描（含资源监视器 / Process Explorer）查不到任何用户态占用；
2. 对该卷执行 `FSCTL_LOCK_VOLUME` 锁卷直接返回成功（`0x0`），因此在**文件资源管理器里右键 U 盘盘符 → “弹出”**可以顺利弹出；
3. 但点击**右下角任务栏托盘 → “安全删除硬件并弹出媒体” → 弹出 U 盘**却反复失败，事件查看器 `System` 日志只记录 `Kernel-PnP` **事件 ID 225：`System (PID 4)` 阻止了 `STORAGE\Volume` 的卸载**；
4. 如果 U 盘包含多分区（例如 Ventoy / PE 启动盘自带的隐藏 FAT16/EFI 分区，无盘符），或者内核过滤驱动/UMDF/PnP 状态异常，托盘发起的整棵设备树 `CM_Request_Device_EjectW` 会直接被 `System (PID 4)` 否决，导致死循环无解。

### 两条弹出路线的本质区别

| 触发方式 | 底层调用路径 | 遇到该 Bug 时的表现 |
| --- | --- | --- |
| 资源管理器右键盘符 → 弹出 | `FlushFileBuffers` → `FSCTL_LOCK_VOLUME` → `FSCTL_DISMOUNT_VOLUME` → `IOCTL_STORAGE_EJECT_MEDIA` | 可弹出卷，但 USB 硬件未断电，留下空盘符 `U 盘 (E:)` |
| 原生系统托盘 → 弹出设备 | `stobject.dll` → 直接调用 PnP 整树卸载 `CM_Request_Device_EjectW` | 直接被 `System (PID 4)` 否决，弹窗报错“正在使用中” |
| **本工具（UsbTrayEjectFix）** | **拦截原生托盘菜单 → 先走盘符卷级刷盘/锁卷/卸载/弹出媒体 → 再静默执行隐藏分区卸载 + 提权 PnP 断电** | **盘符消失 + 设备彻底断电（`CM_PROB_HELD_FOR_EJECT`）+ 托盘图标消失** |

---

## 工作原理

```mermaid
flowchart TD
    A["explorer.exe 启动"] --> B["加载 HKCU COM 代理<br/>{68ddbb56-9d1d-4fd9-89c5-c0da2a625392}"]
    B --> C["UsbTrayEjectFix.dll 加载原版 System32\\stobject.dll<br/>并动态 Hook Delay-Import IAT (TrackPopupMenu / Shell_NotifyIconW)"]
    C --> D["用户点击右下角原生托盘 → 弹出设备"]
    D --> E{"是否包含盘符<br/>(如 E:)?"}
    E -->|否 (MTP 手机 / 声卡 / 显卡坞等)| F["原封不动放行给系统原版 stobject.dll 处理"]
    E -->|是 (USB 存储设备)| G["拦截点击并返回 0 (阻止原版“占用中”报错弹窗)"]
    G --> H["后台线程 (~40ms) 执行盘符路线:<br/>FlushFileBuffers → LOCK → DISMOUNT → EJECT_MEDIA"]
    H --> I["异步拉起无常驻 SYSTEM 任务:<br/>卸载隐藏分区 + 执行 CM_Request_Device_EjectW"]
    H --> J["0.1 秒内秒弹 Windows 原生通知<br/>动态读取设备 PnP 名称 (如“USB 大容量存储设备”)"]
    I --> K["USB 彻底断电 (CM_PROB_HELD_FOR_EJECT)<br/>+ 盘符与托盘图标彻底消失"]
```

关键设计细节：
1. **无侵入 COM 代理**：仅在 `HKCU\Software\Classes\CLSID\{68ddbb56-9d1d-4fd9-89c5-c0da2a625392}\InProcServer32` 注册代理，把调用原封不动转发给 `C:\Windows\System32\stobject.dll`，不修改系统受保护文件。
2. **抗系统更新的动态 IAT Hook**：在内存中解析 `stobject.dll` 的 PE Delay-Import / Import 表，按函数名（`USER32.dll!TrackPopupMenu`、`SHELL32.dll!Shell_NotifyIconW`）动态定位槽位，**无硬编码 RVA 偏移**。
3. **不影响非存储设备（MTP 手机等）**：仅拦截带盘符的存储设备项；MTP 手机、外置声卡、扩展坞、雷电显卡等无盘符设备直接放行给原版 Windows 处理。
4. **0.1 秒秒弹通知 + 后台彻底断电**：约 40ms 完成刷盘、锁卷、卸载与弹出媒体后，立刻动态读取系统原生 PnP 设备名（`CM_DRP_FRIENDLYNAME` / `CM_DRP_DEVICEDESC`）弹出右下角原生“安全地移除硬件”通知；同时异步触发无触发器、零常驻的 SYSTEM 任务 `\UsbTrayEjectFixHelper` 卸载隐藏分区并完成 `CM_Request_Device_EjectW` 彻底断电（无 UAC 弹窗）。

---

## 目录结构

```text
UsbTrayEjectFix/
├── README.md                  # 英文说明文档
├── README_CN.md               # 中文说明文档
├── LICENSE                    # MIT 开源协议
├── src/
│   └── UsbTrayEjectFix.c      # 完整纯 C 源码（零外部头文件依赖）
├── scripts/
│   ├── build.bat              # 一键编译脚本（支持 TinyCC / MinGW-w64 / Clang / MSVC）
│   ├── install.bat            # 管理员一键安装脚本
│   └── uninstall.bat          # 管理员一键卸载还原脚本
└── dist/
    └── UsbTrayEjectFix.dll    # 预编译 x64 Release 二进制
```

---

## 快速安装与卸载

### 安装
1. 下载本仓库（或自行编译 `dist\UsbTrayEjectFix.dll`）。
2. 右键 [`scripts/install.bat`](scripts/install.bat) → **以管理员身份运行**。
3. 脚本会自动完成：
   - 复制 `UsbTrayEjectFix.dll` 到 `C:\Windows\System32\`
   - 注册当前用户的 `HKCU` COM 代理
   - 注册无触发器的按需 SYSTEM 计划任务 `\UsbTrayEjectFixHelper`
   - 重启 `explorer.exe` 立即生效

### 卸载还原
右键 [`scripts/uninstall.bat`](scripts/uninstall.bat) → **以管理员身份运行**，会彻底清理注册表代理、计划任务、`C:\ProgramData\UsbTrayEjectFix` 和 `System32\UsbTrayEjectFix.dll`，恢复系统原状。

---

## 从源码编译

源码 [`src/UsbTrayEjectFix.c`](src/UsbTrayEjectFix.c) 为单文件纯 C 实现，内联了所需的精简 Win32/NT 结构声明，不依赖 Windows SDK 大型头文件，以下任意 64 位 C 编译器均可直接编译：

```bat
:: 方式 1：使用脚本自动检测编译器 (tcc / gcc / clang / cl)
scripts\build.bat

:: 如需开启调试日志（输出到 %TEMP%\UsbTrayEjectFix.log）
scripts\build.bat debug
```

手动编译命令参考：

- **TinyCC (x64)**（最轻量，可通过 `pip install tccbox` 获取）：
  ```bat
  tcc.exe -shared -o dist\UsbTrayEjectFix.dll src\UsbTrayEjectFix.c -luser32 -lkernel32
  ```
- **MinGW-w64 (GCC)**：
  ```bat
  gcc -shared -O2 -s -o dist\UsbTrayEjectFix.dll src\UsbTrayEjectFix.c -luser32 -lkernel32
  ```
- **MSVC (x64 Native Tools Command Prompt)**：
  ```bat
  cl /O2 /LD src\UsbTrayEjectFix.c /Fe:dist\UsbTrayEjectFix.dll user32.lib kernel32.lib
  ```

---

## 注意事项与安全说明

- **仅在 64 位 Windows 11 LTSC 2024 (26100.9974) 上测试通过**，不保证其他 Windows 版本的兼容性。
- 由于本工具通过 COM 代理加载进 `explorer.exe` 并挂钩托盘菜单，部分杀毒软件的启发式引擎可能会报“未知未签名 DLL”。建议直接审查 [`src/UsbTrayEjectFix.c`](src/UsbTrayEjectFix.c) 后自行本地编译。
- 弹出前始终先执行 `FlushFileBuffers` 强制刷盘，确保写入缓存落盘后再卸载卷与断电，保障数据安全。

## License

[MIT](LICENSE)
