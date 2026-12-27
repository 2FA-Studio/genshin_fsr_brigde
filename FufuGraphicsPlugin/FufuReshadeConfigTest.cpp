// 直接调用真实的 Win32 文件和配置实现。所有写入限定在本次测试新建的目录。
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

void test_bridge_without_sync(const Path &sandbox)
{
    const Path plugin = sandbox / L"BridgePlugin";
    const Path defaults = plugin / L"payload" / L"default_config";
    const auto manifest = plugin / L"config.ini";
    PluginSettings settings;
    settings.sync_bridge_config = false;
    auto cfg = resolve_paths(plugin, sandbox / L"游戏", settings);
    GpuPolicy gpu;
    gpu.has_rdna2 = true;
    const auto ini = cfg.bridge_ini();
    std::filesystem::create_directories(ini.parent_path());
    std::filesystem::create_directories(defaults);
    check(write_file_atomic(defaults / L"Dx11FsrBridge.ini",
                            "[Dx11FsrBridge]\nFfxAsyncUpscale=1\nFfxComputeQueue=1\nNgxDlssgMode=4x\n"),
          "写入 Bridge 模板");
    check(!file_exists(ini) && maintain_configs(cfg, gpu), "关闭同步时首次初始化 Bridge");
    const auto initial = read_file(ini).value_or("");
    check(find_ini_value(initial, k_bridge_section, "FfxAsyncUpscale") == "0" &&
          find_ini_value(initial, k_bridge_section, "FfxComputeQueue") == "0", "RDNA2 首次配置关闭异步和计算队列");
    check(find_ini_value(initial, k_bridge_section, "NgxDlssgMode") == "4x", "保留模板中的帧生成倍率");

    const std::string custom = "[Dx11FsrBridge]\nFbFrameGen=1\nNgxDlssgMode=dynamic:144\n";
    check(write_file_atomic(ini, custom), "预置 OSD 保存的设置");
    check(maintain_configs(cfg, gpu) && read_file(ini) == custom, "关闭同步时保留已有 Bridge 设置");
    cfg.settings.reset_configurations = true;
    check(write_file_atomic(manifest, "[ResetConfigurations]\nValue=1\n"), "预置 Bridge 重置请求");
    check(maintain_configs(cfg, gpu) && read_file(ini) == initial, "关闭同步时仍能恢复模板和 RDNA2 策略");
    check(read_file(ini.parent_path() / L"Dx11FsrBridge.ini.bak") == custom, "备份原 Bridge 设置");
    check(read_file(manifest) == "[ResetConfigurations]\nValue=0\n", "重置 Bridge 成功后清除请求");
}

void test_reshade_configuration(const Path &sandbox, const std::string &ini_template)
{
    const Path plugin = sandbox / L"插件";
    const Path game = sandbox / L"游戏";
    const Path defaults = plugin / L"payload" / L"default_config";
    const auto ini = game / L"ReShade.ini";
    const auto preset = game / L"ReShadePreset.ini";
    const auto manifest = plugin / L"config.ini";
    std::filesystem::create_directories(game);
    std::filesystem::create_directories(defaults);
    check(write_file_atomic(defaults / L"ReShade.ini", ini_template), "写入真实 ReShade 模板");
    check(write_file_atomic(defaults / L"ReShadePreset.ini", "[GENERAL]\nDefault=1\n"), "写入默认预设");

    PluginSettings settings;
    settings.enable_bridge = false;
    settings.enable_reshade = true;
    auto cfg = resolve_paths(plugin, game, settings);
    check(maintain_configs(cfg, {}) && prepare_reshade_game_configuration(cfg), "首次安装初始化");
    const auto initial = read_file(ini).value_or("");
    check(find_ini_value(initial, "GENERAL", "PresetPath") == utf8(preset), "初始预设使用游戏目录绝对路径");
    check(find_ini_value(initial, "SCREENSHOT", "SavePath") == utf8(game / L"Screenshots"),
          "初始截图使用游戏目录绝对路径");
    check(std::filesystem::is_directory(game / L"Screenshots"), "截图目录实际存在");
    const auto shaders = plugin / L"payload" / L"ReShade" / L"reshade-shaders";
    check(find_ini_value(initial, "ADDON", "AddonPath") == utf8(shaders / L"Addons"), "插件路径");
    check(find_ini_value(initial, "GENERAL", "TextureSearchPaths") == utf8(shaders / L"Textures"), "纹理路径");

    const std::string custom =
        "[GENERAL]\r\nPresetPath=D:\\用户\\自定义.ini\r\nEffectSearchPaths=old\r\n"
        "[SCREENSHOT]\r\nSavePath=D:\\Shots\r\n[USER]\r\nKeep=1\r\n";
    check(write_file_atomic(ini, custom) && write_file_atomic(preset, "user preset"), "预置用户配置");
    check(maintain_configs(cfg, {}) && read_file(ini) == custom, "已有配置不执行首次覆盖");
    check(prepare_reshade_game_configuration(cfg), "刷新资源路径");
    const auto updated = read_file(ini).value_or("");
    check(find_ini_value(updated, "GENERAL", "PresetPath") == "D:\\用户\\自定义.ini", "保留自定义预设路径");
    check(find_ini_value(updated, "SCREENSHOT", "SavePath") == "D:\\Shots", "保留自定义截图路径");
    check(find_ini_value(updated, "GENERAL", "EffectSearchPaths") == utf8(shaders / L"Shaders"), "更新过期路径");
    check(find_ini_value(updated, "USER", "Keep") == "1" && read_file(preset) == "user preset", "保留无关键和预设");

    // 允许读、禁止删除。强制 MoveFileExW 在写完临时文件后失败，原件和目录必须保持可用。
    {
        FileHandle held(CreateFileW(ini.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
        check(held.handle != INVALID_HANDLE_VALUE, "持有禁止替换的文件句柄");
        check(!write_file_atomic(ini, "partial"), "替换受阻必须返回失败");
        check(read_file(ini) == updated, "原配置仍完整");
        for (const auto &entry : std::filesystem::directory_iterator(game))
            check(entry.path().extension() != L".tmp", "失败后清除临时文件");
    }

    cfg.settings.reset_configurations = true;
    const std::string request = "[ResetConfigurations]\r\nValue = 1\r\n[EnableOsd]\r\nValue = 0\r\n";
    const auto policy = plugin / L"FSR4Policy.ini";
    check(write_file_atomic(policy, "[FSR4Policy]\nFsr4Update=true\n"), "预置旧版策略");
    check(write_file_atomic(manifest, request), "预置含其他最新选项的重置请求");
    check(std::filesystem::remove(defaults / L"ReShadePreset.ini"), "制造部分模板缺失");
    check(!maintain_configs(cfg, {}) && read_file(manifest) == request, "失败不清重置请求");
    check(file_exists(policy), "重置失败保留旧版策略");
    check(read_file(ini) == updated && read_file(preset) == "user preset", "缺模板不部分覆盖");
    check(write_file_atomic(defaults / L"ReShadePreset.ini", "factory preset"), "恢复模板");
    check(maintain_configs(cfg, {}), "重置成功");
    check(!file_exists(policy), "重置成功清理旧版策略");
    check(read_file(game / L"ReShade.ini.bak") == updated, "原配置已备份");
    check(read_file(game / L"ReShadePreset.ini.bak") == "user preset", "原预设已备份");
    check(read_file(preset) == "factory preset", "预设按模板恢复");
    check(read_file(manifest) == "[ResetConfigurations]\r\nValue = 0\r\n[EnableOsd]\r\nValue = 0\r\n",
          "只清重置标志，不改其他设置");
}
} // namespace

int main()
{
    const auto ini_template = read_file(L"ReShade.template.ini");
    if (!ini_template || ini_template->empty())
    {
        std::fprintf(stderr, "缺少 ReShade.template.ini\n");
        return 2;
    }
    const auto sandbox = std::filesystem::temp_directory_path() /
        (L"FufuReShade-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    if (!std::filesystem::create_directory(sandbox))
        return 2;
    test_bridge_without_sync(sandbox);
    test_reshade_configuration(sandbox, *ini_template);
    std::filesystem::remove_all(sandbox);
    std::printf("T15 FufuReshadeConfigTest failures=%d\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
