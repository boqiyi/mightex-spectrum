# Mightex 光谱仪采集

用于实验室光谱采集、波长标定和数据导出的 Windows x64 桌面程序。通过 Mightex SDK 读取 CCD 线阵相机的 3648 个原始 16 位强度值。连接受支持的 1304 系列相机后即可采集。

## 安装与采集

1. 从本仓库的 [v1.2.0 发布页](https://github.com/boqiyi/mightex-spectrum/releases/tag/v1.2.0) 下载 **mightex-spectrum-x64.exe**，放到可写目录。
2. 从 Mightex 官网下载相机软件包。按 [安装与使用说明](docs/安装与使用说明.md#在-windows-11-安装驱动) 安装 x64 驱动，将包内 `SDK/Lib/x64` 的 `CCD_USBCamera_SDK.dll` 和 `LinearCameraUsbLib.dll` 复制到 EXE 同目录。
3. 连接相机，打开程序并等待设备就绪。设置曝光后点击 **开始采集**。如需连续保存，选择 **开始并记录 Excel**。停止后，程序在 EXE 旁的 `recordings` 子目录结算工作簿。

可查看像素或波长轴、放大光谱、用 A/B 游标测量、保存单帧 Excel、导出 CSV，并用参考点或汞灯谱线做波长标定。已有波长标定按设备型号和序列号读取。使用细节、驱动校验值和命令行参数见 [安装与使用说明](docs/安装与使用说明.md)。

## 从源码构建

安装带 Windows SDK、MSVC x64 和 CMake 的 Visual Studio C++ 桌面开发工作负载。CMake 最低版本为 3.23，使用 Visual Studio 2026 时请使用该版本工作负载提供的 CMake。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

脚本构建 Release x64、运行 CTest，并将成功构建的 EXE 放在 `dist`。构建与自检可离线完成。启动采集前按上述步骤放置 Mightex DLL 并连接相机。
