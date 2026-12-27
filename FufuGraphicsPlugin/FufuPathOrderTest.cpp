// 与 2.6.2 一样在同一翻译单元测试匿名命名空间内的真实路径解析，不加载沙箱中的占位 DLL。
#include "FufuGraphicsPlugin.cpp"

#include <cstdio>

namespace
{
int g_failures = 0;

void check(bool ok, const char *message)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++g_failures;
    }
}

void create_fixture(const Path &path, std::string_view data = "component")
{
    std::filesystem::create_directories(path.parent_path());
    check(write_file_atomic(path, data), "创建路径探测样本");
}

void test_component_paths(const Path &sandbox)
{
    const auto plugin = sandbox / L"Plugins" / L"FSR-Bridge-Plugin";
    const auto payload = plugin / L"payload";
    const auto legacy = sandbox / L"FSRGraphicsPayload";
    const auto game = sandbox / L"Game";
    PluginSettings settings;
    settings.enable_optiscaler = settings.enable_reshade = true;
    settings.enable_anti_player_mosaic = settings.enable_texture_loader = true;

    for (const auto &base : { legacy, payload })
    {
        create_fixture(base / L"Bridge" / L"Dx11FsrBridge.dll");
        create_fixture(base / L"ReShade" / L"ReShade64.dll");
        create_fixture(base / L"OptiScaler" / L"OptiScaler.dll");
        create_fixture(base / L"AntiPlayerMosaic" / L"AntiPlayerMosaic.dll");
        create_fixture(base / L"TextureLoader" / L"TextureLoader.dll");
    }
    const auto verify_root = [&](const Path &base)
    {
        const auto cfg = resolve_paths(plugin, game, settings);
        check(cfg.bridge == base / L"Bridge" / L"Dx11FsrBridge.dll", "Bridge 路径优先级");
        check(cfg.reshade == base / L"ReShade" / L"ReShade64.dll", "ReShade 路径优先级");
        check(cfg.optiscaler == base / L"OptiScaler" / L"OptiScaler.dll", "OptiScaler 路径优先级");
        check(cfg.mosaic == base / L"AntiPlayerMosaic" / L"AntiPlayerMosaic.dll", "AntiPlayerMosaic 路径优先级");
        check(cfg.texture_loader == base / L"TextureLoader" / L"TextureLoader.dll", "TextureLoader 路径优先级");
    };
    verify_root(payload);
    std::filesystem::remove_all(payload);
    verify_root(legacy);

    const auto root = payload / L"OptiScaler";
    constexpr auto upscaler = L"amd_fidelityfx_upscaler_dx12.dll";
    constexpr auto framegen = L"amd_fidelityfx_framegeneration_dx12.dll";
    create_fixture(root / L"OptiScaler.dll");
    create_fixture(payload / L"AMD" / framegen, "AMD FG");
    create_fixture(root / L"OptiScaler.ini", "[Libraries]\nOptiDllPath=old\n[FrameGen]\nEnabled=false\n");
    for (const auto &dir : { root, root / L"OptiScaler" })
    {
        create_fixture(dir / upscaler);
        const auto cfg = resolve_paths(plugin, game, settings);
        check(cfg.opti_component == dir, "平铺或嵌套布局必须指向实际组件目录");
        check(maintain_optiscaler(cfg, {}), "非 RTX 也应修复路径");
        const auto text = read_file(root / L"OptiScaler.ini").value_or("");
        check(find_ini_value(text, "Libraries", "OptiDllPath") == utf8(dir), "根目录 INI 写入实际组件路径");
        check(find_ini_value(text, "FrameGen", "Enabled") == "false", "修复路径保留已有帧生成设置");
        check(read_file(dir / framegen) == "AMD FG", "AMD FG 复制到组件目录");
        create_fixture(dir / framegen, "user FG");
        check(maintain_optiscaler(cfg, {}) && read_file(dir / framegen) == "user FG", "保留已有运行库");
        if (dir != root)
        {
            create_fixture(dir / L"nvngx_dlssg.dll");
            // 每次只留一组核心文件，避免外层目录遮蔽嵌套目录漏查的问题。
            for (const auto &sl : { dir / L"streamline", dir, root / L"streamline" })
            {
                for (const auto *name : kStreamlineCoreDlls)
                    create_fixture(sl / name);
                const auto probe = probe_effective_runtime(cfg).streamline;
                check(streamline_core_present(probe), "嵌套布局中找到同目录的五个 Streamline 核心文件");
                check(probe.has_nvngx_dlssg, "从嵌套组件目录找到 DLSS-G");
                for (const auto *name : kStreamlineCoreDlls)
                    check(std::filesystem::remove(sl / name), "移除本轮 Streamline 样本");
            }
        }
        check(std::filesystem::remove(dir / upscaler), "移除本轮标志文件");
    }
}
} // namespace

int main()
{
    const auto sandbox = std::filesystem::temp_directory_path() /
        (L"FufuPaths-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    if (!std::filesystem::create_directory(sandbox))
        return 2;
    test_component_paths(sandbox);
    std::filesystem::remove_all(sandbox);
    std::printf("T6/T12 FufuPathOrderTest failures=%d\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
