#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace fufu_plugin
{
namespace detail
{
inline std::string_view trim(std::string_view s)
{
    constexpr auto spaces = " \t\r\n";
    const auto first = s.find_first_not_of(spaces);
    if (first == s.npos)
        return s.substr(s.size());
    return s.substr(first, s.find_last_not_of(spaces) - first + 1);
}

inline std::string lower(std::string_view s)
{
    std::string out(s);
    for (char &c : out)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return out;
}

inline std::size_t bom_size(std::string_view text)
{
    return text.starts_with("\xEF\xBB\xBF") ? 3 : 0;
}

inline std::string_view newline(std::string_view text)
{
    const auto pos = text.find('\n');
    return pos != text.npos && pos != 0 && text[pos - 1] == '\r' ? "\r\n" : "\n";
}

// 2026-12-27：保留行的原始字节范围，避免修改一个键时把混用的 CRLF/LF、BOM 和注释一起改写。
struct Line
{
    std::string_view raw;
    std::string_view section;
    std::string_view key;
    std::string_view value;
};

inline Line next_line(std::string_view &rest, bool inline_comments = true)
{
    const auto lf = rest.find('\n');
    Line line {};
    line.raw = rest.substr(0, lf == rest.npos ? rest.size() : lf + 1);
    rest.remove_prefix(line.raw.size());
    auto s = trim(line.raw);
    if (s.empty() || s.front() == ';' || s.front() == '#')
        return line;
    if (s.front() == '[')
    {
        const auto end = s.find(']');
        if (end != s.npos)
            line.section = trim(s.substr(1, end - 1));
        return line;
    }
    const auto eq = s.find('=');
    if (eq == s.npos)
        return line;
    line.key = trim(s.substr(0, eq));
    auto value = s.substr(eq + 1);
    if (inline_comments)
    {
        for (auto i = value.find_first_of(";#"); i != value.npos; i = value.find_first_of(";#", i + 1))
        {
            if (i && (value[i - 1] == ' ' || value[i - 1] == '\t'))
            {
                value = value.substr(0, i);
                break;
            }
        }
    }
    line.value = trim(value);
    if (line.value.empty())
        line.value = value.substr(0, 0); // 空值后仍可能有行内注释，分隔空格需留在注释一侧。
    return line;
}

struct IniLocation
{
    std::optional<std::string_view> value;
    std::size_t insert_at = std::string_view::npos;
};

inline IniLocation locate(std::string_view text, std::string_view section, std::string_view key)
{
    const auto target = lower(section);
    const auto name = lower(key);
    IniLocation found;
    auto rest = text.substr(bom_size(text));
    while (!rest.empty())
    {
        const auto line = next_line(rest);
        if (!line.section.empty())
        {
            if (found.insert_at != text.npos)
                break;
            if (lower(line.section) == target)
                found.insert_at = text.size() - rest.size();
        }
        else if (found.insert_at != text.npos && !trim(line.raw).empty())
        {
            if (lower(line.key) == name)
            {
                found.value = line.value;
                break;
            }
            found.insert_at = text.size() - rest.size();
        }
    }
    return found;
}
} // namespace detail

using SettingsMap = std::unordered_map<std::string, std::string>;

inline SettingsMap parse_fufu_config(std::string_view utf8_text)
{
    SettingsMap result;
    std::string section;
    utf8_text.remove_prefix(detail::bom_size(utf8_text));
    while (!utf8_text.empty())
    {
        // 宿主只忽略整行注释，路径里的分号、井号与第二个等号都是值的一部分。
        const auto line = detail::next_line(utf8_text, false);
        if (!line.section.empty())
            section = detail::lower(line.section);
        else if (!section.empty() && section != "general" && detail::lower(line.key) == "value")
            result[section] = line.value;
    }
    return result;
}

inline std::optional<std::string> find_ini_value(std::string_view text, std::string_view section, std::string_view key)
{
    const auto found = detail::locate(text, section, key);
    if (found.value)
        return std::string(*found.value);
    return std::nullopt;
}

inline std::string set_ini_value(std::string_view text, std::string_view section, std::string_view key,
                                 std::string_view value)
{
    const auto found = detail::locate(text, section, key);
    std::string out(text);
    if (found.value)
    {
        const auto offset = static_cast<std::size_t>(found.value->data() - text.data());
        out.replace(offset, found.value->size(), value);
        return out;
    }

    const bool append_section = found.insert_at == text.npos;
    const auto pos = append_section ? text.size() : found.insert_at;
    auto eol = detail::newline(text);
    if (!append_section && pos && text[pos - 1] == '\n')
        eol = text.substr(0, pos).ends_with("\r\n") ? "\r\n" : "\n";
    std::string addition;
    if (pos > detail::bom_size(text) && text[pos - 1] != '\n')
        addition += eol;
    if (append_section)
        addition.append("[").append(section).append("]").append(eol);
    addition.append(key).append("=").append(value).append(eol);
    out.insert(pos, addition);
    return out;
}

inline std::string set_texture_loader_mods_dir(std::string_view text, std::string_view mods_dir)
{
    // TextureLoader.cpp:2629 按末项取值且不识别段，也不剥 BOM。顶层只留一个小写键。
    const auto bom = detail::bom_size(text);
    const auto eol = detail::newline(text);
    std::string out(text.substr(0, bom));
    auto rest = text.substr(bom);
    bool inserted = false;
    const auto insert = [&]()
    {
        if (!out.empty() && out.back() != '\n')
            out += eol;
        out.append("mods_dir=").append(mods_dir).append(eol);
        inserted = true;
    };
    while (!rest.empty())
    {
        const auto line = detail::next_line(rest);
        const bool is_mods = detail::lower(line.key) == "mods_dir";
        if (!inserted && (is_mods || !line.section.empty()))
            insert();
        if (!is_mods)
            out += line.raw;
    }
    if (!inserted)
        insert();
    return out;
}

struct PluginSettings
{
    bool enable_bridge = true;
    bool enable_optiscaler = false;
    bool enable_reshade = false;
    bool enable_anti_player_mosaic = false;
    bool enable_texture_loader = false;
    std::string texture_loader_mod_path;
    bool sync_bridge_config = true;
    std::string upscale_mode = "auto";
    std::string frame_gen_mode = "off";
    std::string dlssg_mode = "2x";
    std::string low_latency_mode = "on";
    std::string low_latency_backend = "auto";
    bool enable_osd = true;
    bool volumetric_cloud_unlock = true;
    bool render_scale_menu = true;
    bool reset_configurations = false;
};

struct ParseResult
{
    PluginSettings settings;
    std::vector<std::string> warnings;
};

inline bool parse_bool(std::string_view raw, bool fallback)
{
    const auto s = detail::lower(detail::trim(raw));
    if (s == "1" || s == "true" || s == "yes" || s == "on")
        return true;
    if (s == "0" || s == "false" || s == "no" || s == "off")
        return false;
    return fallback;
}

inline ParseResult parse_plugin_settings(const SettingsMap &raw)
{
    ParseResult parsed;
    auto &s = parsed.settings;
    SettingsMap values;
    for (const auto &[key, value] : raw)
        values[detail::lower(key)] = detail::trim(value);

    const auto flag = [&](const char *key, bool &target)
    {
        if (const auto it = values.find(key); it != values.end())
            target = parse_bool(it->second, target);
    };
    const auto choice = [&](std::string key, std::string &target, std::initializer_list<std::string_view> allowed)
    {
        const auto it = values.find(detail::lower(key));
        if (it == values.end())
            return;
        const auto value = detail::lower(it->second);
        if (std::find(allowed.begin(), allowed.end(), value) != allowed.end())
            target = value;
        else
            parsed.warnings.push_back(key + " 非法值「" + it->second + "」，使用默认值 " + target);
    };

    flag("enablebridge", s.enable_bridge);
    flag("enableoptiscaler", s.enable_optiscaler);
    flag("enablereshade", s.enable_reshade);
    flag("enableantiplayermosaic", s.enable_anti_player_mosaic);
    flag("enabletextureloader", s.enable_texture_loader);
    if (const auto it = values.find("textureloadermodpath"); it != values.end())
        s.texture_loader_mod_path = it->second;
    flag("syncbridgeconfig", s.sync_bridge_config);
    choice("UpscaleMode", s.upscale_mode, { "auto", "native", "ngx", "off" });
    choice("FrameGenMode", s.frame_gen_mode, { "off", "auto", "native", "ngx" });
    choice("DlssgMode", s.dlssg_mode, { "2x", "3x", "4x", "5x", "6x", "dynamic" });
    choice("LowLatencyMode", s.low_latency_mode, { "off", "on", "boost" });
    choice("LowLatencyBackend", s.low_latency_backend, { "auto", "native", "ngx" });
    flag("enableosd", s.enable_osd);
    flag("volumetriccloudunlock", s.volumetric_cloud_unlock);
    flag("renderscalemenu", s.render_scale_menu);
    flag("resetconfigurations", s.reset_configurations);
    return parsed;
}

struct GpuAdapterInfo
{
    std::uint32_t vendor_id;
    std::uint32_t device_id;
    bool is_software;
    std::string description;
};

struct GpuPolicy
{
    bool has_nvidia = false;
    bool has_nvidia_rtx = false;
    bool has_rdna2 = false;
    std::string primary_name;
};

inline GpuPolicy evaluate_gpu_policy(const std::vector<GpuAdapterInfo> &adapters)
{
    // 2026-12-27：与 gpu_tables.rs 的 AMD_RDNA2、NVIDIA_INT8 同源。GTX 16 支持 INT8 但不能据此部署 DLSS。
    static constexpr std::uint32_t rdna2[] =
    {
        0x73BF, 0x73A5, 0x73AF, 0x73A2, 0x73AB, 0x73AE, 0x73DF, 0x73E3, 0x73E1, 0x73E4, 0x73DE, 0x73FF,
        0x73EF, 0x73F1, 0x73E9, 0x73E8, 0x73EA, 0x73E0, 0x73F0, 0x743F, 0x7422, 0x7421, 0x7423, 0x7424,
        0x7431, 0x1638, 0x164C, 0x1681,
    };
    static constexpr std::uint32_t gtx16[] =
    {
        0x2182, 0x2184, 0x2187, 0x2188, 0x21C4, 0x1F82, 0x1F83, 0x2191, 0x21D1, 0x2192, 0x1F91, 0x1F92,
        0x1F94, 0x1F96, 0x1F99, 0x1F9D, 0x1F95, 0x1FD9, 0x1FDD, 0x1F97, 0x1F98, 0x1F9C, 0x1F9F, 0x1FA0,
    };
    static constexpr std::uint32_t nvidia_int8[] =
    {
        0x1E02, 0x1E03, 0x1E04, 0x1E07, 0x1E81, 0x1E82, 0x1E84, 0x1E87, 0x1E89, 0x1EC2, 0x1EC7, 0x1F02,
        0x1F03, 0x1F06, 0x1F07, 0x1F08, 0x1F42, 0x1F47, 0x2182, 0x2184, 0x2187, 0x2188, 0x21C4, 0x1F82,
        0x1F83, 0x1E90, 0x1ED0, 0x1E91, 0x1ED1, 0x1E93, 0x1ED3, 0x1F10, 0x1F50, 0x1F54, 0x1F11, 0x1F15,
        0x1F51, 0x1F55, 0x1F12, 0x1F14, 0x2191, 0x21D1, 0x2192, 0x1F91, 0x1F92, 0x1F94, 0x1F96, 0x1F99,
        0x1F9D, 0x1F95, 0x1FD9, 0x1FDD, 0x1F97, 0x1F98, 0x1F9C, 0x1F9F, 0x1FA0, 0x1E30, 0x1FB0, 0x1FF0,
        0x1FB1, 0x1FB2, 0x1FF2, 0x1FB6, 0x1FBA, 0x1FB7, 0x1FBB, 0x1FBC, 0x1FB8, 0x1FB9, 0x1FF9, 0x2203,
        0x2204, 0x2205, 0x2206, 0x2207, 0x2208, 0x220A, 0x2216, 0x2414, 0x2482, 0x2484, 0x2486, 0x2487,
        0x2488, 0x2489, 0x248C, 0x248D, 0x248E, 0x24C7, 0x24C8, 0x24C9, 0x2501, 0x2503, 0x2509, 0x2544,
        0x2508, 0x2582, 0x2583, 0x2584, 0x25A7, 0x25A9, 0x25AD, 0x25ED, 0x25A6, 0x25AA, 0x2420, 0x2460,
        0x249C, 0x24DC, 0x249D, 0x24DD, 0x2520, 0x2521, 0x2560, 0x2561, 0x2523, 0x2563, 0x25A0, 0x25E0,
        0x25A2, 0x25A5, 0x25E2, 0x25E5, 0x25AB, 0x25AC, 0x25EC, 0x2230, 0x2231, 0x2232, 0x2233, 0x24B0,
        0x2531, 0x2571, 0x25B0, 0x25B2, 0x25B6, 0x2438, 0x24B6, 0x24B7, 0x24B8, 0x24B9, 0x24BB, 0x24BA,
        0x25B8, 0x25B9, 0x25BA, 0x25BB, 0x25BD, 0x25BC, 0x2684, 0x2685, 0x2702, 0x2704, 0x2705, 0x2709,
        0x2782, 0x2783, 0x2786, 0x2788, 0x2803, 0x2805, 0x2808, 0x2882, 0x2717, 0x2757, 0x27A0, 0x27E0,
        0x2820, 0x2860, 0x28A0, 0x28E0, 0x28A1, 0x28E1, 0x2822, 0x28A3, 0x28E3, 0x26B1, 0x26B2, 0x26B3,
        0x27B0, 0x27B1, 0x27B2, 0x28B0, 0x2730, 0x27BA, 0x27BB, 0x28B8, 0x28B9, 0x28BA, 0x28BB, 0x2B85,
        0x2B87, 0x2B8C, 0x2C02, 0x2C05, 0x2F04, 0x2F06, 0x2D04, 0x2D05, 0x2D83, 0x2C18, 0x2C58, 0x2C19,
        0x2C59, 0x2F18, 0x2F58, 0x2D18, 0x2D58, 0x2D19, 0x2D59, 0x2D98, 0x2DD8, 0x2BB1, 0x2BB4,
    };
    GpuPolicy gpu;
    for (const auto &adapter : adapters)
    {
        if (adapter.is_software)
            continue;
        if (gpu.primary_name.empty())
            gpu.primary_name = adapter.description;
        const auto matches = [&](const auto &table)
        {
            return std::find(std::begin(table), std::end(table), adapter.device_id) != std::end(table);
        };
        if (adapter.vendor_id == 0x1002 && matches(rdna2))
            gpu.has_rdna2 = true;
        if (adapter.vendor_id == 0x10DE)
        {
            gpu.has_nvidia = true;
            const auto name = detail::lower(adapter.description);
            if (!matches(gtx16) && name.find("gtx 16") == name.npos &&
                (matches(nvidia_int8) || name.find("rtx") != name.npos))
                gpu.has_nvidia_rtx = true;
        }
    }
    return gpu;
}

struct IniMutation
{
    std::string section;
    std::string key;
    std::string value;
};

inline constexpr char k_bridge_section[] = "Dx11FsrBridge";

inline std::vector<IniMutation> build_bridge_first_init_mutations(const GpuPolicy &gpu)
{
    const char *async = gpu.has_rdna2 ? "0" : "1";
    return { { k_bridge_section, "FfxAsyncUpscale", async }, { k_bridge_section, "FfxComputeQueue", async } };
}

inline std::vector<IniMutation> build_bridge_sync_mutations(const PluginSettings &settings)
{
    if (!settings.sync_bridge_config)
        return {};
    std::vector<IniMutation> changes;
    const auto set = [&](const char *key, const std::string &value)
    {
        changes.push_back({ k_bridge_section, key, value });
    };
    // 关闭功能时保留上次后端，方便用户在 OSD 内重新开启。
    set("FbUpscale", settings.upscale_mode == "off" ? "0" : "1");
    if (settings.upscale_mode != "off")
        set("FbUpscaleBackend", settings.upscale_mode);
    set("FbFrameGen", settings.frame_gen_mode == "off" ? "0" : "1");
    if (settings.frame_gen_mode != "off")
        set("FbFrameGenBackend", settings.frame_gen_mode);
    set("NgxDlssgMode", settings.dlssg_mode);
    set("FbLowLatency", settings.low_latency_mode);
    set("FbLowLatencyBackend", settings.low_latency_backend);
    set("FbOsd", settings.enable_osd ? "1" : "0");
    set("VolumetricCloudUnlock", settings.volumetric_cloud_unlock ? "1" : "0");
    set("RenderScaleMenu", settings.render_scale_menu ? "1" : "0");
    return changes;
}

struct EffectiveBridgeConfig
{
    bool enabled = true;
    bool upscale = true;
    std::string upscale_backend = "auto";
    bool frame_gen = false;
    std::string frame_gen_backend = "auto";
    std::string dlssg_mode = "2x";
    std::string low_latency = "on";
    std::string low_latency_backend = "auto";
    bool osd = true;
    bool volumetric_cloud_unlock = true;
    bool render_scale_menu = true;
    bool transparent_jitter = true;
};

inline EffectiveBridgeConfig parse_effective_bridge_config(std::string_view bridge_ini_text,
                                                            const PluginSettings &fallback_settings)
{
    const auto flag = [&](const char *key, bool fallback)
    {
        const auto value = find_ini_value(bridge_ini_text, k_bridge_section, key);
        return value ? parse_bool(*value, fallback) : fallback;
    };
    const auto read = [&](const char *key, const std::string &fallback)
    {
        return find_ini_value(bridge_ini_text, k_bridge_section, key).value_or(fallback);
    };
    // 关闭同步后，缺键遵循 Bridge 自身的读取默认值，不能让启动器中未生效的选择参与审计。
    const PluginSettings defaults;
    const auto &s = fallback_settings.sync_bridge_config ? fallback_settings : defaults;
    EffectiveBridgeConfig cfg;
    cfg.enabled = flag("Enabled", true);
    cfg.upscale = flag("FbUpscale", fallback_settings.sync_bridge_config && s.upscale_mode != "off");
    cfg.upscale_backend = read("FbUpscaleBackend", s.upscale_mode == "off" ? "auto" : s.upscale_mode);
    // Dx11FsrBridge.cpp:2951 的超分后端只接受精确小写，非法值落到 native。
    if (cfg.upscale_backend != "ngx" && cfg.upscale_backend != "auto")
        cfg.upscale_backend = "native";
    cfg.frame_gen = flag("FbFrameGen", s.frame_gen_mode != "off");
    const auto fg_fallback = s.frame_gen_mode == "off" ? "auto" : s.frame_gen_mode;
    cfg.frame_gen_backend = detail::lower(read("FbFrameGenBackend", fg_fallback));
    if (cfg.frame_gen_backend != "native" && cfg.frame_gen_backend != "ngx")
        cfg.frame_gen_backend = "auto";
    cfg.dlssg_mode = detail::lower(read("NgxDlssgMode", s.dlssg_mode));
    cfg.low_latency = detail::lower(read("FbLowLatency", s.low_latency_mode));
    cfg.low_latency_backend = detail::lower(read("FbLowLatencyBackend", s.low_latency_backend));
    cfg.osd = flag("FbOsd", s.enable_osd);
    cfg.volumetric_cloud_unlock = flag("VolumetricCloudUnlock", s.volumetric_cloud_unlock);
    cfg.render_scale_menu = flag("RenderScaleMenu", s.render_scale_menu);
    cfg.transparent_jitter = flag("FbTransparentJitter", true);
    return cfg;
}

enum class ResolvedBackend
{
    Off, Native, Ngx
};

inline ResolvedBackend resolve_effective_upscale_backend(const EffectiveBridgeConfig &cfg, const GpuPolicy &gpu)
{
    if (!cfg.enabled || !cfg.upscale)
        return ResolvedBackend::Off;
    if (cfg.upscale_backend == "ngx" || (cfg.upscale_backend == "auto" && gpu.has_nvidia_rtx))
        return ResolvedBackend::Ngx;
    return ResolvedBackend::Native;
}

inline ResolvedBackend resolve_effective_framegen_backend(const EffectiveBridgeConfig &cfg, const GpuPolicy &gpu)
{
    if (!cfg.enabled || !cfg.frame_gen)
        return ResolvedBackend::Off;
    if (cfg.frame_gen_backend == "native")
        return ResolvedBackend::Native;
    if (cfg.frame_gen_backend == "ngx")
        return ResolvedBackend::Ngx;
    if (cfg.upscale)
        return resolve_effective_upscale_backend(cfg, gpu);
    return gpu.has_nvidia_rtx ? ResolvedBackend::Ngx : ResolvedBackend::Native;
}

inline constexpr std::array<const char *, 5> kStreamlineCoreDlls =
{
    "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "sl.reflex.dll", "sl.pcl.dll"
};

enum class StreamlineStatus
{
    Ready, MissingCoreDll, VersionMismatch, MissingDlssg
};

struct StreamlineProbe
{
    bool has_interposer = false;
    bool has_common = false;
    bool has_dlss_g = false;
    bool has_reflex = false;
    bool has_pcl = false;
    std::string interposer_version;
    bool has_nvngx_dlssg = false;
};

inline bool streamline_core_present(const StreamlineProbe &probe)
{
    return probe.has_interposer && probe.has_common && probe.has_dlss_g && probe.has_reflex && probe.has_pcl;
}

inline StreamlineStatus evaluate_streamline_status(const StreamlineProbe &probe, bool optiscaler_enabled)
{
    if (!streamline_core_present(probe))
        return StreamlineStatus::MissingCoreDll;
    if (!probe.interposer_version.starts_with("2.14.16."))
        return StreamlineStatus::VersionMismatch;
    if (!optiscaler_enabled && !probe.has_nvngx_dlssg)
        return StreamlineStatus::MissingDlssg;
    return StreamlineStatus::Ready;
}

struct RuntimeAvailability
{
    bool has_amd_ffx_upscaler = false;
    bool has_amd_ffx_framegen = false;
    bool has_nvidia_dlss = false;
    StreamlineProbe streamline;
    bool has_optiscaler_dll = false;
};

struct FileCopyOp
{
    std::string relative_source;
    std::string relative_dest;
};

inline std::vector<FileCopyOp> plan_optiscaler_runtime_sync(bool is_rtx, bool optiscaler_nested,
                                                           const RuntimeAvailability &runtime)
{
    // 源与目的均相对 payload，主 DLL 始终在外层，只有组件目录随发行布局变化。
    const std::string dest = optiscaler_nested ? "OptiScaler\\OptiScaler\\" : "OptiScaler\\";
    std::vector<FileCopyOp> ops;
    if (runtime.has_amd_ffx_framegen)
        ops.push_back({ "AMD\\amd_fidelityfx_framegeneration_dx12.dll",
                        dest + "amd_fidelityfx_framegeneration_dx12.dll" });
    if (is_rtx && runtime.has_nvidia_dlss)
    {
        ops.push_back({ "NVIDIA\\DLSS\\nvngx_dlss.dll", dest + "nvngx_dlss.dll" });
        ops.push_back({ "NVIDIA\\DLSS\\nvngx_dlss.license.txt", dest + "nvngx_dlss.license.txt" });
    }
    if (is_rtx && streamline_core_present(runtime.streamline))
    {
        for (const auto *name : kStreamlineCoreDlls)
            ops.push_back({ std::string("NVIDIA\\Streamline\\") + name, dest + "streamline\\" + name });
        if (runtime.streamline.has_nvngx_dlssg)
            ops.push_back({ "NVIDIA\\Streamline\\nvngx_dlssg.dll", dest + "nvngx_dlssg.dll" });
    }
    return ops;
}

inline std::vector<IniMutation> build_optiscaler_managed_mutations(std::string_view opti_component_dir_utf8)
{
    auto dir = detail::trim(opti_component_dir_utf8);
    while (dir.ends_with('\\') || dir.ends_with('/'))
        dir.remove_suffix(1);
    return
    {
        { "FSR", "Fsr4Update", "auto" },
        { "FSR", "UpscalerIndex", "auto" },
        { "FSR", "Fsr4ForceEnableInt8", "auto" },
        { "FSR", "FsrNonLinearColorSpace", "true" },
        { "Spoofing", "Dxgi", "false" },
        { "Libraries", "OptiDllPath", std::string(dir) },
        { "Log", "LogToFile", "true" },
        { "Log", "LogLevel", "2" },
        { "Log", "SingleFile", "true" },
        { "Log", "LogAsync", "false" },
        { "Log", "LogAsyncThreads", "1" },
        { "FrameGen", "Enabled", "auto" },
        { "FrameGen", "FGInput", "auto" },
        { "FrameGen", "FGOutput", "auto" }
    };
}

enum class ComponentId
{
    ReShade, Bridge, OptiScaler, AntiPlayerMosaic, TextureLoader
};

inline std::vector<ComponentId> plan_load_order(const PluginSettings &settings)
{
    std::vector<ComponentId> order;
    if (settings.enable_reshade)
        order.push_back(ComponentId::ReShade);
    if (settings.enable_bridge)
        order.push_back(ComponentId::Bridge);
    if (settings.enable_optiscaler)
        order.push_back(ComponentId::OptiScaler);
    if (settings.enable_anti_player_mosaic)
        order.push_back(ComponentId::AntiPlayerMosaic);
    if (settings.enable_texture_loader)
        order.push_back(ComponentId::TextureLoader);
    return order;
}

struct ResetOutcome
{
    bool should_clear_reset_flag = false;
    std::vector<std::string> errors;
};

inline bool should_clear_reset_flag(bool all_reset_steps_succeeded)
{
    return all_reset_steps_succeeded;
}

enum class WaitResult
{
    Ready, ShutdownRequested, TimedOut
};

inline WaitResult wait_for_trigger_loop(std::function<bool()> is_ready, std::function<bool()> is_shutdown,
                                        std::function<void()> sleep_step, std::uint64_t timeout_ms,
                                        std::uint64_t poll_interval_ms, std::function<std::uint64_t()> now_ms)
{
    const auto start = now_ms();
    std::uint64_t last_poll = start;
    bool first = true;
    for (;;)
    {
        if (is_shutdown())
            return WaitResult::ShutdownRequested;
        const auto now = now_ms();
        if (now - start >= timeout_ms)
            return WaitResult::TimedOut;
        if (first || now - last_poll >= poll_interval_ms)
        {
            first = false;
            last_poll = now;
            if (is_ready())
                return WaitResult::Ready;
        }
        if (is_shutdown())
            return WaitResult::ShutdownRequested;
        sleep_step();
    }
}

struct SiblingFuFuState
{
    bool plugin_active = false;
    SettingsMap settings;
};

inline std::vector<std::string> audit_conflicts_and_runtime(const PluginSettings &settings,
                                                           const EffectiveBridgeConfig &effective_bridge,
                                                           const GpuPolicy &gpu, const RuntimeAvailability &runtime,
                                                           const SiblingFuFuState &fufu_state)
{
    std::vector<std::string> warnings;
    const auto &cfg = effective_bridge;
    const bool bridge = settings.enable_bridge && cfg.enabled;
    if (fufu_state.plugin_active)
    {
        const auto &fufu = fufu_state.settings;
        const auto on = [&](const std::string &key)
        {
            const auto it = fufu.find(key);
            return it != fufu.end() && parse_bool(it->second, false);
        };
        if (bridge && cfg.render_scale_menu && on("lowrenderscale"))
            warnings.emplace_back("FuFuPlugin LowRenderScale 与 RenderScaleMenu 重复控制渲染精度，请关闭其中一项。");
        if (bridge && cfg.frame_gen && fufu.contains("vsync") && !parse_bool(fufu.at("vsync"), true))
            warnings.emplace_back("FuFuPlugin VSync=0，帧生成时建议关闭游戏垂直同步。");
        if (settings.enable_anti_player_mosaic)
        {
            for (const auto *key : { "DisableCharFade", "HideUID", "HideProfileUID", "DisableUnderwaterMask" })
                if (on(detail::lower(key)))
                    warnings.emplace_back(std::string("UnlockerIsland ") + key + " 与 AntiPlayerMosaic 重复 Hook。");
        }
        if (bridge && cfg.volumetric_cloud_unlock && on("enablevolumetriccloud"))
            warnings.emplace_back("FuFuPlugin EnableVolumetricCloud 与 VolumetricCloudUnlock 重复控制体积云。");
        if (bridge && cfg.transparent_jitter && on("enabletransparentjitter"))
            warnings.emplace_back("FuFuPlugin EnableTransparentJitter 与 FbTransparentJitter 重复控制透明抖动。");
        if (bridge && cfg.osd && on("enablefreecam") && fufu.contains("freecamkey") && fufu.at("freecamkey") == "45")
            warnings.emplace_back("FuFuPlugin FreeCamKey=45 与 Bridge OSD 共用 Insert，请更改自由视角热键。");
    }
    if (settings.enable_optiscaler && !settings.enable_bridge)
        warnings.emplace_back("未启用 Bridge，单独启用 OptiScaler 无法接管原生 FSR2。");
    if (!bridge)
        return warnings;

    const auto upscale = resolve_effective_upscale_backend(cfg, gpu);
    if (upscale == ResolvedBackend::Native && !runtime.has_amd_ffx_upscaler)
        warnings.emplace_back("原生超分缺少 payload\\AMD\\amd_fidelityfx_upscaler_dx12.dll。");
    if (upscale == ResolvedBackend::Ngx && !runtime.has_nvidia_dlss)
        warnings.emplace_back("未检测到内置 nvngx_dlss.dll，请检查 DLSS 超分运行库。");

    const auto fg = resolve_effective_framegen_backend(cfg, gpu);
    if (fg == ResolvedBackend::Native && !runtime.has_amd_ffx_framegen)
        warnings.emplace_back("缺少 amd_fidelityfx_framegeneration_dx12.dll，原生 FFX FG 不可用，将退回直通。");
    if (fg == ResolvedBackend::Ngx)
    {
        std::string reason;
        switch (evaluate_streamline_status(runtime.streamline, settings.enable_optiscaler))
        {
        case StreamlineStatus::Ready:
            return warnings;
        case StreamlineStatus::MissingCoreDll:
            reason = "Streamline 核心 DLL 不全";
            break;
        case StreamlineStatus::VersionMismatch:
            reason = "sl.interposer.dll 版本不符，需要 2.14.16.*";
            break;
        case StreamlineStatus::MissingDlssg:
            reason = "缺少 nvngx_dlssg.dll";
            break;
        }
        warnings.push_back(reason + (runtime.has_amd_ffx_framegen ?
            "，DLSS-G 将回退 FFX FG。" :
            "，FFX FG 运行库 amd_fidelityfx_framegeneration_dx12.dll 也缺失，帧生成将完全不可用。"));
    }
    return warnings;
}
} // namespace fufu_plugin
