# 原神 FSR Bridge 3.0 · FufuLauncher 插件

适用于 Windows x64 的 `YuanShen.exe` 和 `GenshinImpact.exe`。默认只启用 Bridge，使用原生 FSR 超分和帧生成无需另装 OptiScaler 或解帧工具。

## 安装与升级

退出游戏。升级前把原插件目录备份到 `Plugins` 以外，尤其要保存 `config.ini` 和自己改过的组件配置。以下路径从 FufuLauncher 目录算起，任选一种方式安装。

- **手动安装**　将 `FSR-Bridge-Plugin.v<版本>.zip` 的内容解压到 `Plugins\FSR-Bridge-Plugin\`。该目录应直接包含 `FSR-Bridge-Plugin.dll`、`config.ini` 和 `payload`。若下载了 Actions 的 artifact，先解开外层压缩包，再取其中的插件 ZIP。
- **本地 Lua 安装**　将插件 ZIP 存为 `Plugins\_local_test\package.zip`，在启动器的插件商店 Lua 测试窗口运行 `Install-FufuPlugin.lua` 的内容。脚本会清空 `_local_test\staging`，先在那里校验文件，再解压到插件目录。请勿在暂存目录存放其他文件。找不到本地 ZIP 时会尝试在线下载。
- **商店安装**　商店提供 `FSR-Bridge-Plugin` 后，可从商店安装。`Install-FufuPlugin-Marketplace.lua` 始终使用启动器的下载接口，忽略本地测试 ZIP。

刷新插件列表或重启启动器，启用插件并打开设置。**升级会替换根目录的 `config.ini`**，请参照备份重新设置选项，保留新版本的清单和控件。如果之前用游戏内面板保存设置，首次启动前先关闭 `SyncBridgeConfig`。

在游戏图形设置中将抗锯齿选为 **FSR2**。按 **Insert** 打开 Bridge 面板，检查生效的超分和帧生成后端。在 RTX 上使用 GitHub ZIP 且尚未补齐 NVIDIA 运行库时，先选 `UpscaleMode=native`，保留 `FrameGenMode=off`。

## 让启动器或游戏内面板管理设置

启动器中的各项保存在 `config.ini` 同名段的 `Value` 中。`SyncBridgeConfig=1` 是默认值，每次启动会将下面八项写入 `payload\Bridge\Dx11FsrBridge.ini`。在游戏内 OSD 保存的这些设置会被下次同步覆盖。

| 设置 | 默认值 | 可选值与作用 |
| --- | --- | --- |
| `UpscaleMode` | `auto` | 自动在 RTX 上优先 DLSS，其他显卡用 FSR。`native` 选择 FSR4/3/2，`ngx` 选择 DLSS，`off` 关闭超分。 |
| `FrameGenMode` | `off` | `native` 使用 FSR-FG，`ngx` 使用 DLSS-G。`auto` 跟随实际超分后端，关闭超分时按显卡选择。切换后重启游戏。 |
| `DlssgMode` | `2x` | `2x` 至 `6x` 或 `dynamic`。可用倍率取决于显卡和驱动。 |
| `LowLatencyMode` | `on` | `off`、`on`、`boost`。加速仅适用于 Reflex，DLSS-G 会自动启用 Reflex。 |
| `LowLatencyBackend` | `auto` | 自动选择，或用 `native` 指定 AMD Anti-Lag 2、`ngx` 指定 NVIDIA Reflex。 |
| `EnableOsd` | `1` | 启用 Insert 面板。 |
| `VolumetricCloudUnlock` | `1` | 解锁体积云。 |
| `RenderScaleMenu` | `1` | 扩展游戏渲染精度档位。 |

要保留 OSD 保存的设置，或手动指定 `NgxDlssgMode=dynamic:144` 等高级值，请设 `SyncBridgeConfig=0`。此时日常启动沿用已有的 Bridge 配置。首次缺少配置时仍会从模板创建，主动重置也仍然有效。

### 组件和重置

- `EnableBridge=1` 接管原生 FSR2。`EnableOptiScaler=1` 可启用转接，需同时开启 Bridge。插件会维护 `OptiDllPath`，启动时补齐缺失的可用运行库。
- `EnableReShade=1` 需要 `ReShade64.dll`。首次启用会在游戏目录补齐缺失的 `ReShade.ini` 和 `ReShadePreset.ini`，保留已有的预设与截图路径。
- `EnableAntiPlayerMosaic=1` 开启反虚化等功能。`EnableTextureLoader=1` 开启纹理加载，`TextureLoaderModPath` 留空时使用 `TextureLoader.dll` 旁的 `Mods` 目录。以上可选组件默认关闭。
- `ResetConfigurations` 默认关闭。设为 `1` 后请关闭配置页再启动游戏，避免页面的旧值写回。插件先将已启用组件的现有配置备份为同名 `.bak`，再从 `payload\default_config` 恢复。开启 ReShade 时也会重置游戏目录的预设。全部成功后该项自动返回 `0`，请重新打开配置页查看。

## 补齐可选运行库

GitHub ZIP 已带 AMD 超分和帧生成 DLL。NVIDIA 运行库及 `ReShade64.dll` 需另行取得，Lua 脚本只检查和复制本地文件。下列目标路径相对于 `Plugins\FSR-Bridge-Plugin\`。

1. 从 [NVIDIA Streamline v2.14.16](https://github.com/NVIDIA-RTX/Streamline/releases/tag/v2.14.16) 取生产版 `bin\x64` 下的文件。将 `nvngx_dlss.dll` 与 `nvngx_dlss.license.txt` 放入 `payload\NVIDIA\DLSS\`。
2. 在 `payload\NVIDIA\Streamline\` 放入 `nvngx_dlssg.dll`、`sl.interposer.dll`、`sl.common.dll`、`sl.dlss_g.dll`、`sl.reflex.dll` 和 `sl.pcl.dll`。五个 `sl.*.dll` 应来自同一版 `2.14.16.*`。一并保留 `nvngx_dlss.license.txt`、`reflex.license.txt` 和发行包根目录的 `license.txt`、`3rd-party-licenses.md`，后两者分别命名为 `Streamline-LICENSE.txt`、`Streamline-3rd-party-licenses.md`。
3. 需要 ReShade 时，从 [ReShade 官网](https://reshade.me/) 获取带 Add-on 支持的版本，将 64 位 `ReShade64.dll` 放入 `payload\ReShade\` 后再启用该组件。

有源码时，也可在仓库根目录按需运行 `.\tools\Update-UpstreamComponents.ps1 -Component Dlss` 或 `-Component ReShade`。将 `SharedResources\NVIDIA\DLSS`、`SharedResources\NVIDIA\Streamline` 或 `SharedResources\ReShade\runtime\ReShade64.dll` 复制到上述对应位置。版本和哈希可查 `upstream-versions.json`。

## 与 FuFuPlugin 共存和故障排查

插件只读检查同级已启用的 `FuFuPlugin`，冲突会写入日志。建议每项功能只交给一个插件控制。

- 检查 `LowRenderScale` 与 `RenderScaleMenu`、`EnableVolumetricCloud` 与 `VolumetricCloudUnlock`、`EnableTransparentJitter` 与 `FbTransparentJitter`。启用帧生成时建议关闭游戏内垂直同步。
- 使用 AntiPlayerMosaic 时检查 `DisableCharFade`、`HideUID`、`HideProfileUID`、`DisableUnderwaterMask`。自由视角启用且 `FreeCamKey=45` 时，需更改热键以免与 Insert 冲突。
- 加载失败时，检查游戏目录是否还有其他工具部署的 `dbghelp.dll`、`dxgi.dll` 或 `d3d11.dll` 代理，按原工具说明停用冲突组件。启用的 DLL 缺失或已被其他工具加载也会导致插件停止加载。
- 在线升级会暂存原有的入口、清单、Bridge 和两份 AMD 核心 DLL，校验失败时尝试恢复。中途取消可能留下 `_install_backup`。先备份现场，再把该目录中的文件按相对路径恢复并移走备份目录。其他已覆盖的文件需要从安装前备份恢复。
- 再次启动会重写 `FSR-Bridge-Plugin.log`。请先保存该日志和 `payload\Bridge\Dx11FsrBridge.log`，隐去个人信息，附上显卡型号、版本和复现步骤提交到 [Issues](https://github.com/AizawaHikaru233/genshin_fsr_brigde/issues)。

## 从源码构建

在 Windows x64 的 VS 开发者 PowerShell 中进入仓库根目录。准备 MSVC C++、Windows SDK、CMake、Ninja、Git 和 7-Zip。单独构建插件无需 Tauri 安装器。

```powershell
.\tools\Fetch-NgxHeaders.ps1 -Verify
git clone --depth 1 https://github.com/optiscaler/OptiScaler.git OptiScaler-src
git -C OptiScaler-src submodule update --init --depth 1 -- external/FidelityFX-SDK-v2
```

按 `.github/workflows/build-fufu-plugin.yml` 的 DirectStorage 步骤从 NuGet 获取 `Microsoft.Direct3D.DirectStorage 1.3.0`，核对 SHA-256 后将 `native\bin\x64` 中的 `dstorage.dll` 和 `dstoragecore.dll` 放入 `TextureLoader\third_party\dstorage\bin\x64\`。另需在 `assets\FpsUnlockPackage\Feedback.txt` 中填写反馈方式。

```powershell
cmake -S FufuGraphicsPlugin -B build-fufu-tests -G Ninja -DCMAKE_BUILD_TYPE=Release -DFUFU_BUILD_TESTS=ON
cmake --build build-fufu-tests
ctest --test-dir build-fufu-tests --output-on-failure --no-tests=error
lua FufuGraphicsPlugin/tests/test_lua_installers.lua
python FufuGraphicsPlugin/tests/test_fufu_plugin_static.py
.\Build-OnlineInstaller.ps1 -Configuration Release -FufuOnly -GithubOnly -FetchUpstream
```

脚本测试需要 Lua、Python 3 以及 PyYAML 或 Ruby。构建会生成 `dist\github-release\FSR-Bridge-Plugin.v<版本>.zip`。去掉 `-GithubOnly` 会额外生成供本机使用的 `dist\FSR-Bridge-Plugin.v<版本>.zip`，其中包含 NVIDIA 和 ReShade 运行库。使用 `-IncludeFufuPlugin` 可随 FPS 构建一起打包，需准备 GUI 安装器。默认只构建 FPS。

也可在 GitHub Actions 手动运行 **Build Fufu Graphics Plugin**。工作流在 Windows 上运行三个 CTest，检查 Bridge 后端、四个 DLL 版本及 ZIP 文件清单，然后上传验证过的 GitHub ZIP 和两份 Lua 脚本。发布时勾选 `publish_release`，填写与版本一致的 `release_tag`（如 `v3.0.0`）和可选的 `release_notes`。
