#include "FufuPluginLogic.h"

#include <atomic>
#include <cstdio>
#include <thread>

namespace
{
using namespace fufu_plugin;

int g_failures = 0;

// Windows CI 用 Release 构建，不能依赖会被 NDEBUG 移除的 assert。
void check(bool ok, const char *expr, int line)
{
    if (!ok)
    {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++g_failures;
    }
}

#define CHECK(...) check((__VA_ARGS__), #__VA_ARGS__, __LINE__)

bool contains(const std::vector<std::string> &messages, std::string_view text)
{
    for (const auto &message : messages)
        if (message.find(text) != message.npos)
            return true;
    return false;
}

SettingsMap by_key(const std::vector<IniMutation> &mutations)
{
    SettingsMap values;
    for (const auto &item : mutations)
        CHECK(values.emplace(item.section + "." + item.key, item.value).second);
    return values;
}

void test_fufu_values()
{
    const auto raw = parse_fufu_config(
        "\xEF\xBB\xBF[GENERAL]\r\nValue = 9\nName = 图形插件\n;[Ignored]\r\n"
        "[EnableBridge]\nType = bool\r\nValue= 1 \r\n #Value=0\n; Value=2\n"
        "[TextureLoaderModPath]\nvalue =   \n[Custom]\r\nVaLuE = D:\\模组 #1\\a=b;2");
    CHECK(raw.size() == 3);
    CHECK(!raw.contains("general"));
    CHECK(raw.at("enablebridge") == "1");
    CHECK(raw.at("textureloadermodpath").empty());
    CHECK(raw.at("custom") == "D:\\模组 #1\\a=b;2");
}

void test_ini_sections()
{
    const std::string original =
        "\xEF\xBB\xBF[Dx11FsrBridge]\r\n; 保留\r\nFbUpscale = 1  ; 开关\r\n\r\n"
        "[Log]\nLevel=2\n\n[Log.Categories]\n# 保留行尾\nGPU=4";
    auto text = set_ini_value(original, "dx11fsrbridge", "FBUPSCALE", "0");
    CHECK(text.find("\xEF\xBB\xBF[Dx11FsrBridge]\r\n; 保留\r\nFbUpscale = 0  ; 开关\r\n") == 0);
    CHECK(find_ini_value(text, "Dx11FsrBridge", "FbUpscale") == "0");
    text = set_ini_value(text, "Dx11FsrBridge", "FbOsd", "1");
    CHECK(text.find("; 开关\r\nFbOsd=1\r\n\r\n[Log]\nLevel=2\n\n") != text.npos);
    CHECK(!find_ini_value(text, "Log.Categories", "FbOsd"));
    CHECK(text.ends_with("[Log.Categories]\n# 保留行尾\nGPU=4"));
    text = set_ini_value(text, "New", "A", "3");
    CHECK(text.ends_with("GPU=4\r\n[New]\r\nA=3\r\n"));
    CHECK(find_ini_value(text, "new", "a") == "3");
    CHECK(set_ini_value(text, "New", "A", "3") == text);
}

void test_settings_validation()
{
    const auto parsed = parse_plugin_settings({
        { "UpscaleMode", "  NgX\t" }, { "framegenmode", "NATIVE" }, { "dlssgmode", " DyNAMIC " },
        { "lowlatencymode", "BoOst" }, { "lowlatencybackend", " native " },
        { "enablebridge", "Off" }, { "enableoptiscaler", " YeS" }, { "enablereshade", "True" },
        { "enableantiplayermosaic", "1" }, { "enabletextureloader", "ON" }, { "enableosd", "0" },
        { "volumetriccloudunlock", "FalSe" }, { "renderscalemenu", "NO" },
        { "syncbridgeconfig", "maybe" }, { "resetconfigurations", "maybe" }
    });
    const auto &s = parsed.settings;
    CHECK(parsed.warnings.empty());
    CHECK(s.upscale_mode == "ngx" && s.frame_gen_mode == "native" && s.dlssg_mode == "dynamic");
    CHECK(s.low_latency_mode == "boost" && s.low_latency_backend == "native");
    CHECK(!s.enable_bridge && s.enable_optiscaler && s.enable_reshade && s.enable_anti_player_mosaic);
    CHECK(s.enable_texture_loader && !s.enable_osd && !s.volumetric_cloud_unlock && !s.render_scale_menu);
    CHECK(s.sync_bridge_config && !s.reset_configurations);

    const SettingsMap invalid =
    {
        { "UpscaleMode", "xESS" }, { "FrameGenMode", "2x" }, { "DlssgMode", "dynamic:144" },
        { "LowLatencyMode", "fast" }, { "LowLatencyBackend", "off" }
    };
    const auto bad = parse_plugin_settings(invalid);
    CHECK(bad.settings.upscale_mode == "auto" && bad.settings.frame_gen_mode == "off");
    CHECK(bad.settings.dlssg_mode == "2x" && bad.settings.low_latency_mode == "on");
    CHECK(bad.settings.low_latency_backend == "auto" && bad.warnings.size() == invalid.size());
    for (const auto &[key, value] : invalid)
        CHECK(std::any_of(bad.warnings.begin(), bad.warnings.end(), [&](const std::string &message)
        {
            return message.find(key) != message.npos && message.find(value) != message.npos;
        }));
}

void test_gpu_policy()
{
    const auto gtx = evaluate_gpu_policy({
        { 0x10DE, 0x2684, true, "RTX software" }, { 0x1002, 0x73BF, true, "RX software" },
        { 0x10DE, 0x2184, false, "GTX 1660" }
    });
    CHECK(gtx.has_nvidia && !gtx.has_nvidia_rtx && !gtx.has_rdna2 && gtx.primary_name == "GTX 1660");
    for (const auto id : { 0x1E04u, 0x2204u, 0x2684u, 0x2B85u })
        CHECK(evaluate_gpu_policy({ { 0x10DE, id, false, "" } }).has_nvidia_rtx);
    CHECK(evaluate_gpu_policy({ { 0x10DE, 0, false, "GeForce RtX 4070" } }).has_nvidia_rtx);
    for (const auto id : { 0x73BFu, 0x73DFu, 0x73FFu, 0x743Fu, 0x1638u, 0x164Cu, 0x1681u })
    {
        const auto amd = evaluate_gpu_policy({ { 0x1002, id, false, "AMD" } });
        CHECK(amd.has_rdna2 && !amd.has_nvidia);
        CHECK(by_key(build_bridge_first_init_mutations(amd)) == SettingsMap{
            { "Dx11FsrBridge.FfxAsyncUpscale", "0" }, { "Dx11FsrBridge.FfxComputeQueue", "0" } });
    }
    const auto rx = evaluate_gpu_policy({ { 0x1002, 0x7550, false, "RX 9070 XT" } });
    CHECK(!rx.has_rdna2);
    CHECK(by_key(build_bridge_first_init_mutations(rx)) == SettingsMap{
        { "Dx11FsrBridge.FfxAsyncUpscale", "1" }, { "Dx11FsrBridge.FfxComputeQueue", "1" } });
}

void test_bridge_sync()
{
    PluginSettings s;
    s.sync_bridge_config = false;
    CHECK(build_bridge_sync_mutations(s).empty());
    s.sync_bridge_config = true;
    s.upscale_mode = "off";
    const auto off = by_key(build_bridge_sync_mutations(s));
    CHECK(off.at("Dx11FsrBridge.FbUpscale") == "0" && off.at("Dx11FsrBridge.FbFrameGen") == "0");
    CHECK(!off.contains("Dx11FsrBridge.FbUpscaleBackend") && !off.contains("Dx11FsrBridge.FbFrameGenBackend"));
    s.upscale_mode = "native";
    s.frame_gen_mode = "ngx";
    s.low_latency_mode = "boost";
    s.low_latency_backend = "ngx";
    s.dlssg_mode = "4x";
    CHECK(by_key(build_bridge_sync_mutations(s)) == SettingsMap{
        { "Dx11FsrBridge.FbUpscale", "1" }, { "Dx11FsrBridge.FbUpscaleBackend", "native" },
        { "Dx11FsrBridge.FbFrameGen", "1" }, { "Dx11FsrBridge.FbFrameGenBackend", "ngx" },
        { "Dx11FsrBridge.NgxDlssgMode", "4x" }, { "Dx11FsrBridge.FbLowLatency", "boost" },
        { "Dx11FsrBridge.FbLowLatencyBackend", "ngx" }, { "Dx11FsrBridge.FbOsd", "1" },
        { "Dx11FsrBridge.VolumetricCloudUnlock", "1" }, { "Dx11FsrBridge.RenderScaleMenu", "1" } });
}

void test_optiscaler_keys()
{
    for (const std::string root : { "D:\\OptiScaler", "D:\\OptiScaler\\OptiScaler" })
    {
        CHECK(by_key(build_optiscaler_managed_mutations(root + "\\/")) == SettingsMap{
            { "FSR.Fsr4Update", "auto" }, { "FSR.UpscalerIndex", "auto" }, { "FSR.Fsr4ForceEnableInt8", "auto" },
            { "FSR.FsrNonLinearColorSpace", "true" }, { "Spoofing.Dxgi", "false" }, { "Libraries.OptiDllPath", root },
            { "Log.LogToFile", "true" }, { "Log.LogLevel", "2" }, { "Log.SingleFile", "true" },
            { "Log.LogAsync", "false" }, { "Log.LogAsyncThreads", "1" },
            { "FrameGen.Enabled", "auto" }, { "FrameGen.FGInput", "auto" }, { "FrameGen.FGOutput", "auto" } });
    }
}

void test_load_order()
{
    constexpr std::array order = { ComponentId::ReShade, ComponentId::Bridge, ComponentId::OptiScaler,
                                   ComponentId::AntiPlayerMosaic, ComponentId::TextureLoader };
    for (unsigned mask = 0; mask < (1u << order.size()); ++mask)
    {
        PluginSettings s;
        s.enable_reshade = (mask & 1) != 0;
        s.enable_bridge = (mask & 2) != 0;
        s.enable_optiscaler = (mask & 4) != 0;
        s.enable_anti_player_mosaic = (mask & 8) != 0;
        s.enable_texture_loader = (mask & 16) != 0;
        std::vector<ComponentId> expected;
        for (std::size_t i = 0; i < order.size(); ++i)
            if (mask & (1u << i))
                expected.push_back(order[i]);
        CHECK(plan_load_order(s) == expected);
    }
}

void test_sibling_conflicts()
{
    // 取自 FuFuPlugin 1.7.3 的相关 Value。HideUID 默认已开，只有双边同时接管才应报警。
    SiblingFuFuState sibling { true, parse_fufu_config(
        "[General]\nVersion = 1.7.3\n[LowRenderScale]\nValue = 0\n[VSync]\nValue = 1\n"
        "[DisableCharFade]\nValue = 0\n[HideUID]\nValue = 1\n[HideProfileUID]\nValue = 0\n"
        "[DisableUnderwaterMask]\nValue = 0\n[EnableFreeCam]\nValue = 0\n[FreeCamKey]\nValue = 45\n") };
    PluginSettings s;
    EffectiveBridgeConfig cfg;
    RuntimeAvailability runtime;
    runtime.has_amd_ffx_upscaler = true;
    runtime.has_amd_ffx_framegen = true;
    const auto audit = [&]()
    {
        return audit_conflicts_and_runtime(s, cfg, {}, runtime, sibling);
    };
    CHECK(audit().empty());
    sibling.settings["lowrenderscale"] = "1";
    sibling.settings["vsync"] = "0";
    sibling.settings["enablevolumetriccloud"] = "1";
    sibling.settings["enabletransparentjitter"] = "1";
    sibling.settings["disablecharfade"] = "1";
    sibling.settings["disableunderwatermask"] = "1";
    CHECK(!contains(audit(), "VSync"));
    s.enable_anti_player_mosaic = true;
    cfg.frame_gen = true;
    auto warnings = audit();
    for (const auto *key : { "LowRenderScale", "VSync", "EnableVolumetricCloud", "EnableTransparentJitter",
                             "DisableCharFade", "HideUID", "DisableUnderwaterMask" })
        CHECK(contains(warnings, key));
    CHECK(warnings.size() == 7);
    s.enable_bridge = false;
    s.enable_anti_player_mosaic = false;
    s.enable_optiscaler = true;
    warnings = audit();
    CHECK(warnings.size() == 1 && contains(warnings, "OptiScaler") && contains(warnings, "FSR2"));
}

void test_framegen_fallback()
{
    EffectiveBridgeConfig cfg;
    cfg.upscale = false;
    cfg.frame_gen = true;
    cfg.frame_gen_backend = "native";
    RuntimeAvailability runtime;
    const auto audit = [&]()
    {
        return audit_conflicts_and_runtime({}, cfg, {}, runtime, {});
    };
    auto warnings = audit();
    CHECK(warnings.size() == 1 && contains(warnings, "amd_fidelityfx_framegeneration_dx12.dll"));
    CHECK(contains(warnings, "不可用") && contains(warnings, "直通"));
    cfg.frame_gen_backend = "ngx";
    warnings = audit();
    CHECK(contains(warnings, "Streamline") && contains(warnings, "amd_fidelityfx_framegeneration_dx12.dll"));
    CHECK(contains(warnings, "完全不可用") && !contains(warnings, "回退 FFX FG"));
    runtime.has_amd_ffx_framegen = true;
    CHECK(contains(audit(), "回退 FFX FG"));
}

void test_streamline_and_sync()
{
    const StreamlineProbe ready { true, true, true, true, true, "2.14.16.101", true };
    CHECK(evaluate_streamline_status(ready, false) == StreamlineStatus::Ready);
    for (auto member : { &StreamlineProbe::has_interposer, &StreamlineProbe::has_common,
                         &StreamlineProbe::has_dlss_g, &StreamlineProbe::has_reflex, &StreamlineProbe::has_pcl })
    {
        auto missing = ready;
        missing.*member = false;
        CHECK(evaluate_streamline_status(missing, false) == StreamlineStatus::MissingCoreDll);
        CHECK(evaluate_streamline_status(missing, true) == StreamlineStatus::MissingCoreDll);
    }
    StreamlineProbe probe;
    probe.has_interposer = true;
    CHECK(evaluate_streamline_status(probe, false) == StreamlineStatus::MissingCoreDll);
    probe = ready;
    probe.interposer_version = "2.13.0.0";
    probe.has_nvngx_dlssg = false;
    CHECK(evaluate_streamline_status(probe, false) == StreamlineStatus::VersionMismatch);
    CHECK(evaluate_streamline_status(probe, true) == StreamlineStatus::VersionMismatch);
    probe.interposer_version = ready.interposer_version;
    CHECK(evaluate_streamline_status(probe, false) == StreamlineStatus::MissingDlssg);
    CHECK(evaluate_streamline_status(probe, true) == StreamlineStatus::Ready);

    RuntimeAvailability runtime { true, true, true, ready, true };
    for (bool nested : { false, true })
    {
        const std::string dir = nested ? "OptiScaler\\OptiScaler\\" : "OptiScaler\\";
        SettingsMap copied;
        for (const auto &op : plan_optiscaler_runtime_sync(true, nested, runtime))
            CHECK(copied.emplace(op.relative_source, op.relative_dest).second);
        CHECK(copied.size() == 9);
        for (const std::string name : { "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll",
                                        "sl.reflex.dll", "sl.pcl.dll" })
            CHECK(copied.at("NVIDIA\\Streamline\\" + name) == dir + "streamline\\" + name);
        CHECK(copied.at("NVIDIA\\DLSS\\nvngx_dlss.dll") == dir + "nvngx_dlss.dll");
        CHECK(copied.at("NVIDIA\\DLSS\\nvngx_dlss.license.txt") == dir + "nvngx_dlss.license.txt");
        CHECK(copied.at("NVIDIA\\Streamline\\nvngx_dlssg.dll") == dir + "nvngx_dlssg.dll");
        CHECK(copied.at("AMD\\amd_fidelityfx_framegeneration_dx12.dll") ==
              dir + "amd_fidelityfx_framegeneration_dx12.dll");
        const auto amd = plan_optiscaler_runtime_sync(false, nested, runtime);
        CHECK(amd.size() == 1 && amd.front().relative_dest == dir + "amd_fidelityfx_framegeneration_dx12.dll");
    }
}

void test_effective_bridge()
{
    const GpuPolicy rtx { true, true, false, "RTX 4090" };
    PluginSettings s;
    s.sync_bridge_config = false;
    const std::string ini =
        "[Dx11FsrBridge]\nFbFrameGen=1\nFbFrameGenBackend=auto\nNgxDlssgMode=dynamic:144\n"
        "FbUpscale=1\nFbUpscaleBackend=native\nRenderScaleMenu=0\nFbTransparentJitter=0\nFbOsd=1\n";
    CHECK(build_bridge_sync_mutations(s).empty());
    auto cfg = parse_effective_bridge_config(ini, s);
    CHECK(cfg.dlssg_mode == "dynamic:144" && cfg.frame_gen && !cfg.render_scale_menu && !cfg.transparent_jitter);
    CHECK(resolve_effective_upscale_backend(cfg, rtx) == ResolvedBackend::Native);
    CHECK(resolve_effective_framegen_backend(cfg, rtx) == ResolvedBackend::Native);
    RuntimeAvailability runtime;
    runtime.has_amd_ffx_upscaler = true;
    runtime.has_amd_ffx_framegen = true;
    SiblingFuFuState sibling { true, { { "vsync", "0" }, { "lowrenderscale", "1" }, { "enablefreecam", "1" },
                                       { "freecamkey", "45" }, { "hideprofileuid", "1" },
                                       { "enabletransparentjitter", "1" } } };
    s.enable_anti_player_mosaic = true;
    const auto audit = [&]()
    {
        return audit_conflicts_and_runtime(s, cfg, rtx, runtime, sibling);
    };
    const auto warnings = audit();
    CHECK(warnings.size() == 3 && contains(warnings, "VSync") && contains(warnings, "Insert"));
    CHECK(contains(warnings, "HideProfileUID") && !contains(warnings, "Streamline"));
    sibling.plugin_active = false;
    CHECK(audit().empty());
    cfg.upscale_backend = "auto";
    CHECK(resolve_effective_upscale_backend(cfg, rtx) == ResolvedBackend::Ngx);
    CHECK(resolve_effective_upscale_backend(cfg, {}) == ResolvedBackend::Native);
    cfg.upscale = false;
    CHECK(resolve_effective_framegen_backend(cfg, rtx) == ResolvedBackend::Ngx);
    CHECK(resolve_effective_framegen_backend(cfg, {}) == ResolvedBackend::Native);
}

void test_reset_and_texture_loader()
{
    CHECK(!should_clear_reset_flag(false));
    CHECK(should_clear_reset_flag(true));
    const std::string ini =
        "; mods_dir 注释\r\nmods_dir = old\r\ngdds_enabled=1\r\n[General]\r\nmods_dir=old2\r\nMods_Dir=old3\r\n";
    const auto cleared = set_texture_loader_mods_dir(ini, "");
    CHECK(cleared.find("mods_dir=\r\ngdds_enabled=1\r\n[General]") != cleared.npos);
    CHECK(cleared.find("old") == cleared.npos && cleared.ends_with("[General]\r\n"));
    CHECK(cleared.find("mods_dir=") == cleared.rfind("mods_dir="));
    const auto custom = set_texture_loader_mods_dir("[General]\nmods_dir=x\n", "D:\\模组");
    CHECK(custom.starts_with("mods_dir=D:\\模组\n[General]\n") && custom.find("=x") == custom.npos);
    CHECK(set_texture_loader_mods_dir(custom, "D:\\模组") == custom);
}

void test_trigger_wait()
{
    std::atomic<bool> shutdown { false };
    std::uint64_t time = 0;
    int polls = 0;
    int sleeps = 0;
    const auto stopped = [&]()
    {
        return shutdown.load(std::memory_order_acquire);
    };
    const auto clock = [&]()
    {
        return time;
    };
    const auto step = [&]()
    {
        ++sleeps;
        time += 5;
    };
    const auto ready = [&]()
    {
        return ++polls == 3;
    };
    const auto cancel = [&]()
    {
        step();
        std::thread detach([&]()
        {
            shutdown.store(true, std::memory_order_release);
        });
        detach.join();
    };
    CHECK(wait_for_trigger_loop(ready, stopped, cancel, 30, 5, clock) == WaitResult::ShutdownRequested);
    CHECK(polls == 1 && sleeps == 1);
    shutdown.store(false);
    time = polls = sleeps = 0;
    CHECK(wait_for_trigger_loop(ready, stopped, step, 30, 5, clock) == WaitResult::Ready);
    CHECK(polls == 3 && sleeps == 2 && time == 10);
    time = polls = sleeps = 0;
    CHECK(wait_for_trigger_loop(ready, stopped, step, 10, 5, clock) == WaitResult::TimedOut);
    CHECK(polls == 2 && sleeps == 2 && time == 10);
}

void run(const char *name, void (*test)())
{
    const int before = g_failures;
    test();
    std::printf("%s %s\n", before == g_failures ? "PASS" : "FAIL", name);
}
} // namespace

int main()
{
    run("T1 test_fufu_values", test_fufu_values);
    run("T2 test_ini_sections", test_ini_sections);
    run("T3 test_settings_validation", test_settings_validation);
    run("T4 test_gpu_policy", test_gpu_policy);
    run("T5 test_bridge_sync", test_bridge_sync);
    run("T6 test_optiscaler_keys", test_optiscaler_keys);
    run("T7 test_load_order", test_load_order);
    run("T8 test_sibling_conflicts", test_sibling_conflicts);
    run("T11 test_framegen_fallback", test_framegen_fallback);
    run("T12 test_streamline_and_sync", test_streamline_and_sync);
    run("T14 test_effective_bridge", test_effective_bridge);
    run("T15 test_reset_and_texture_loader", test_reset_and_texture_loader);
    run("T16 test_trigger_wait", test_trigger_wait);
    return g_failures == 0 ? 0 : 1;
}
