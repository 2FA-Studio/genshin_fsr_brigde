#include "FufuPluginLogic.h"

#include <windows.h>
#include <dxgi.h>
#include <winver.h>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
using namespace fufu_plugin;
using Path = std::filesystem::path;

std::atomic<bool> g_shutdown_requested { false };
std::atomic<HANDLE> g_log_handle { INVALID_HANDLE_VALUE };
static_assert(std::atomic<HANDLE>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);

bool shutdown_requested() noexcept
{
    return g_shutdown_requested.load(std::memory_order_acquire);
}

void close_log_handle_no_lock() noexcept
{
    const HANDLE log = g_log_handle.exchange(INVALID_HANDLE_VALUE);
    if (log != INVALID_HANDLE_VALUE)
        CloseHandle(log);
}

void write_log(std::string_view message) noexcept
{
    const HANDLE log = g_log_handle.load();
    if (log == INVALID_HANDLE_VALUE || shutdown_requested())
        return;
    DWORD written = 0;
    WriteFile(log, message.data(), static_cast<DWORD>(message.size()), &written, nullptr);
    WriteFile(log, "\r\n", 2, &written, nullptr);
}

std::string utf8(const Path &path)
{
    const auto bytes = path.u8string();
    return std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}

Path module_path(HMODULE module)
{
    std::wstring name(32768, L'\0');
    const DWORD length = GetModuleFileNameW(module, name.data(), static_cast<DWORD>(name.size()));
    if (!length || length >= name.size())
        return {};
    name.resize(length);
    return Path(name);
}

bool file_exists(const Path &path)
{
    const DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

struct FileHandle
{
    HANDLE handle;

    explicit FileHandle(HANDLE h) : handle(h)
    {
    }
    FileHandle(const FileHandle &) = delete;
    FileHandle &operator=(const FileHandle &) = delete;

    ~FileHandle()
    {
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }
};

std::optional<std::string> read_file(const Path &path)
{
    FileHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (file.handle == INVALID_HANDLE_VALUE)
        return std::nullopt;
    LARGE_INTEGER size {};
    if (!GetFileSizeEx(file.handle, &size) || size.QuadPart < 0 || size.QuadPart > MAXDWORD)
        return std::nullopt;
    std::string bytes(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    if (!bytes.empty() && (!ReadFile(file.handle, bytes.data(), static_cast<DWORD>(bytes.size()), &got, nullptr) ||
                           got != bytes.size()))
        return std::nullopt;
    return bytes;
}

// 2026-12-27：不截断原件。首次创建也不能覆盖读模板期间由宿主或另一实例刚写好的配置。
bool write_file_atomic(const Path &path, std::string_view text, bool replace = true,
                       const std::string *expected = nullptr)
{
    if (text.size() > MAXDWORD)
        return false;
    Path temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) +
            L"." + std::to_wstring(GetTickCount64()) + L".tmp";
    const HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    struct TempGuard
    {
        const Path &path;
        bool renamed = false;
        ~TempGuard()
        {
            if (!renamed)
                DeleteFileW(path.c_str());
        }
    } guard { temp };
    DWORD written = 0;
    const bool flushed = (text.empty() ||
                          (WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) &&
                           written == text.size())) && FlushFileBuffers(file);
    if (!CloseHandle(file) || !flushed)
        return false;
    // 宿主整文件保存，等临时文件落盘再核对原件，尽量缩短并发覆盖窗口。
    if (expected && read_file(path) != *expected)
        return false;
    const DWORD flags = replace ? MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH : MOVEFILE_WRITE_THROUGH;
    guard.renamed = MoveFileExW(temp.c_str(), path.c_str(), flags) != FALSE;
    return guard.renamed;
}

std::string apply_mutations(std::string text, const std::vector<IniMutation> &changes)
{
    for (const auto &change : changes)
        text = set_ini_value(text, change.section, change.key, change.value);
    return text;
}

template <class Edit>
bool edit_config(const Path &path, Edit edit)
{
    const auto current = read_file(path);
    if (!current)
        return false;
    const std::optional<std::string> changed = edit(*current);
    return changed && (*changed == *current || write_file_atomic(path, *changed, true, &*current));
}

std::string file_version(const Path &path)
{
    DWORD unused = 0;
    const DWORD size = GetFileVersionInfoSizeW(path.c_str(), &unused);
    if (size == 0)
        return {};
    std::vector<std::uint8_t> bytes(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, bytes.data()))
        return {};
    void *data = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(bytes.data(), L"\\", &data, &length) || !data || length < sizeof(VS_FIXEDFILEINFO))
        return {};
    const auto *info = static_cast<const VS_FIXEDFILEINFO *>(data);
    if (info->dwSignature != 0xFEEF04BDu)
        return {};
    return std::to_string(HIWORD(info->dwFileVersionMS)) + "." + std::to_string(LOWORD(info->dwFileVersionMS)) +
           "." + std::to_string(HIWORD(info->dwFileVersionLS)) + "." + std::to_string(LOWORD(info->dwFileVersionLS));
}

GpuPolicy detect_gpu()
{
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))))
    {
        write_log("无法创建 DXGI 工厂，使用默认 GPU 策略。");
        return {};
    }
    std::vector<GpuAdapterInfo> adapters;
    for (UINT i = 0; ; ++i)
    {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, adapter.GetAddressOf())))
            break;
        DXGI_ADAPTER_DESC1 desc {};
        if (SUCCEEDED(adapter->GetDesc1(&desc)))
            adapters.push_back({ desc.VendorId, desc.DeviceId, (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0,
                                 utf8(desc.Description) });
    }
    return evaluate_gpu_policy(adapters);
}

struct BootstrapConfig
{
    PluginSettings settings;
    Path plugin;
    Path game;
    Path payload;
    Path bridge;
    Path optiscaler;
    Path reshade;
    Path mosaic;
    Path texture_loader;
    Path opti_component;

    Path component(ComponentId id) const
    {
        switch (id)
        {
        case ComponentId::ReShade: return reshade;
        case ComponentId::Bridge: return bridge;
        case ComponentId::OptiScaler: return optiscaler;
        case ComponentId::AntiPlayerMosaic: return mosaic;
        case ComponentId::TextureLoader: return texture_loader;
        }
        return {};
    }

    Path bridge_ini() const
    {
        return bridge.parent_path() / L"Dx11FsrBridge.ini";
    }

    Path opti_ini() const
    {
        return optiscaler.parent_path() / L"OptiScaler.ini";
    }

    Path texture_ini() const
    {
        return texture_loader.parent_path() / L"TextureLoader.ini";
    }
};

BootstrapConfig resolve_paths(const Path &plugin, const Path &game, const PluginSettings &settings)
{
    BootstrapConfig cfg;
    cfg.settings = settings;
    cfg.plugin = plugin;
    cfg.game = game;
    cfg.payload = plugin / L"payload";
    // 2.6.2 的 FufuPathOrderTest 记录了旧 Lite 目录残留遮蔽新版 DLL 的问题，旧路径只能末位回退。
    const auto legacy = plugin.parent_path().parent_path() / L"FSRGraphicsPayload";
    const auto locate = [&](const Path &folder, const Path &name)
    {
        const auto relative = folder / name;
        for (const auto &candidate : { cfg.payload / relative, plugin / relative, plugin / name,
                                       plugin.parent_path() / relative, plugin.parent_path() / L"payload" / relative,
                                       legacy / relative })
        {
            if (file_exists(candidate))
                return candidate;
        }
        return cfg.payload / relative;
    };
    cfg.bridge = locate(L"Bridge", L"Dx11FsrBridge.dll");
    cfg.optiscaler = locate(L"OptiScaler", L"OptiScaler.dll");
    cfg.reshade = locate(L"ReShade", L"ReShade64.dll");
    cfg.mosaic = locate(L"AntiPlayerMosaic", L"AntiPlayerMosaic.dll");
    cfg.texture_loader = locate(L"TextureLoader", L"TextureLoader.dll");

    const Path root = cfg.optiscaler.parent_path();
    const Path nested = root / L"OptiScaler";
    constexpr auto marker = L"amd_fidelityfx_upscaler_dx12.dll";
    cfg.opti_component = !file_exists(root / marker) && file_exists(nested / marker) ? nested : root;
    return cfg;
}

bool reject_game_directory_proxies(const Path &game)
{
    for (const auto *name : { L"dbghelp.dll", L"dxgi.dll", L"d3d11.dll" })
    {
        const auto path = game / name;
        const HMODULE loaded = GetModuleHandleW(name);
        if (file_exists(path) || (loaded && _wcsicmp(module_path(loaded).c_str(), path.c_str()) == 0))
        {
            write_log("游戏目录存在代理冲突，停止加载 " + utf8(path));
            return true;
        }
    }
    return false;
}

bool prepare_reshade_game_configuration(const BootstrapConfig &cfg)
{
    const auto root = cfg.reshade.parent_path() / L"reshade-shaders";
    return edit_config(cfg.game / L"ReShade.ini", [&](const std::string &ini) -> std::optional<std::string>
    {
        // 三条资源路径随插件移动，预设和截图路径则属于用户。
        std::vector<IniMutation> changes =
        {
            { "ADDON", "AddonPath", utf8(root / L"Addons") },
            { "GENERAL", "EffectSearchPaths", utf8(root / L"Shaders") },
            { "GENERAL", "TextureSearchPaths", utf8(root / L"Textures") }
        };
        // 2026-12-27：宿主启动注入器时以启动器目录为工作目录，缺省路径须锚定游戏目录。
        if (find_ini_value(ini, "GENERAL", "PresetPath").value_or("").empty())
            changes.push_back({ "GENERAL", "PresetPath", utf8(cfg.game / L"ReShadePreset.ini") });
        if (find_ini_value(ini, "SCREENSHOT", "SavePath").value_or("").empty())
        {
            std::error_code ec;
            std::filesystem::create_directories(cfg.game / L"Screenshots", ec);
            if (ec)
            {
                write_log("无法创建 ReShade 截图目录 " + utf8(cfg.game / L"Screenshots"));
                return std::nullopt;
            }
            changes.push_back({ "SCREENSHOT", "SavePath", utf8(cfg.game / L"Screenshots") });
        }
        return apply_mutations(ini, changes);
    });
}

struct PendingConfig
{
    Path path;
    std::optional<std::string> original;
    std::string text;
};

ResetOutcome initialize_configurations(const BootstrapConfig &cfg, const GpuPolicy &gpu)
{
    const auto &s = cfg.settings;
    const bool reset = s.reset_configurations;
    const auto defaults = cfg.payload / L"default_config";
    ResetOutcome outcome;
    std::vector<PendingConfig> pending;
    const auto stage = [&](const Path &target, const std::vector<IniMutation> &changes = {})
    {
        const bool exists = file_exists(target);
        if (exists && !reset)
            return;
        auto original = exists ? read_file(target) : std::nullopt;
        if (exists && !original)
        {
            outcome.errors.push_back("无法读取原配置 " + utf8(target));
            return;
        }
        const Path source = defaults / target.filename();
        auto content = read_file(source);
        if (!content || content->empty())
        {
            outcome.errors.push_back("配置模板缺失、为空或不可读 " + utf8(source));
            return;
        }
        pending.push_back({ target, std::move(original), apply_mutations(std::move(*content), changes) });
    };
    // 2026-12-27：关闭日常同步只保护已有设置，首次创建和主动重置仍需应用 RDNA2 策略。
    if (s.enable_bridge)
        stage(cfg.bridge_ini(), build_bridge_first_init_mutations(gpu));
    if (s.enable_optiscaler)
        stage(cfg.opti_ini(), build_optiscaler_managed_mutations(utf8(cfg.opti_component)));
    if (s.enable_texture_loader)
        stage(cfg.texture_ini());
    if (s.enable_reshade)
    {
        stage(cfg.game / L"ReShade.ini");
        stage(cfg.game / L"ReShadePreset.ini");
    }
    if (!outcome.errors.empty())
        return outcome;

    // 任何模板或备份失败都不得先覆盖另一份原件。多文件重置中断时保留请求，方便排障重试。
    for (const auto &item : pending)
    {
        Path backup = item.path;
        backup += L".bak";
        if (item.original && !write_file_atomic(backup, *item.original))
            outcome.errors.push_back("备份失败 " + utf8(item.path));
    }
    if (!outcome.errors.empty())
        return outcome;
    for (const auto &item : pending)
    {
        const auto *expected = item.original ? &*item.original : nullptr;
        if (!write_file_atomic(item.path, item.text, item.original.has_value(), expected))
        {
            outcome.errors.push_back("配置已变更或写入失败 " + utf8(item.path));
            return outcome;
        }
    }
    if (reset && s.enable_reshade && !prepare_reshade_game_configuration(cfg))
        outcome.errors.push_back("重置 ReShade 路径失败");
    if (reset && outcome.errors.empty())
    {
        const auto policy = cfg.plugin / L"FSR4Policy.ini";
        if (!DeleteFileW(policy.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND)
            outcome.errors.push_back("无法清理旧版策略 " + utf8(policy));
    }
    outcome.should_clear_reset_flag = reset && should_clear_reset_flag(outcome.errors.empty());
    return outcome;
}

bool clear_reset_request(const Path &path)
{
    // PluginConfiguration.cs:440 使用配置页打开时的快照。这里只基于最新文件改一个 Value。
    return edit_config(path, [](const std::string &latest)
    {
        if (!parse_bool(find_ini_value(latest, "ResetConfigurations", "Value").value_or(""), false))
            return latest;
        return set_ini_value(latest, "ResetConfigurations", "Value", "0");
    });
}

StreamlineProbe probe_streamline(const Path &dir)
{
    const auto has = [&](std::size_t index)
    {
        return file_exists(dir / kStreamlineCoreDlls[index]);
    };
    return { has(0), has(1), has(2), has(3), has(4), file_version(dir / kStreamlineCoreDlls[0]),
             file_exists(dir / L"nvngx_dlssg.dll") };
}

RuntimeAvailability probe_payload(const BootstrapConfig &cfg)
{
    return
    {
        file_exists(cfg.payload / L"AMD" / L"amd_fidelityfx_upscaler_dx12.dll"),
        file_exists(cfg.payload / L"AMD" / L"amd_fidelityfx_framegeneration_dx12.dll"),
        file_exists(cfg.payload / L"NVIDIA" / L"DLSS" / L"nvngx_dlss.dll"),
        probe_streamline(cfg.payload / L"NVIDIA" / L"Streamline"),
        file_exists(cfg.optiscaler)
    };
}

RuntimeAvailability probe_effective_runtime(const BootstrapConfig &cfg)
{
    auto runtime = probe_payload(cfg);
    const Path root = cfg.optiscaler.parent_path();
    const bool opti = cfg.settings.enable_optiscaler && runtime.has_optiscaler_dll;
    if (opti && file_exists(cfg.opti_component / L"amd_fidelityfx_framegeneration_dx12.dll"))
        runtime.has_amd_ffx_framegen = true;

    // NgxDlssG.cpp:1782 按候选目录整体选取，不能把几个残缺目录拼成一套看似可用的运行库。
    const Path bridge = cfg.bridge.parent_path();
    const Path payload = bridge.parent_path();
    std::vector<Path> candidates = { payload / L"NVIDIA" / L"Streamline", payload / L"OptiScaler" / L"streamline" };
    if (opti)
    {
        candidates.push_back(root / L"streamline");
        candidates.push_back(root);
        // 2026-12-27：嵌套布局的主 DLL 留在外层，运行库则按 OptiDllPath 同步到组件目录。
        if (cfg.opti_component != root)
        {
            candidates.push_back(cfg.opti_component / L"streamline");
            candidates.push_back(cfg.opti_component);
        }
    }
    candidates.push_back(bridge / L"streamline");
    runtime.streamline = {};
    for (const auto &dir : candidates)
    {
        auto probe = probe_streamline(dir);
        if (!streamline_core_present(probe))
            continue;
        probe.has_nvngx_dlssg = probe.has_nvngx_dlssg || file_exists(dir.parent_path() / L"nvngx_dlssg.dll") ||
                                (opti && file_exists(cfg.opti_component / L"nvngx_dlssg.dll")) ||
                                file_exists(payload / L"NVIDIA" / L"DLSS" / L"nvngx_dlssg.dll");
        runtime.streamline = probe;
        if (opti || probe.has_nvngx_dlssg)
            break;
    }
    return runtime;
}

bool maintain_optiscaler(const BootstrapConfig &cfg, const GpuPolicy &gpu)
{
    // 组件目录可能随升级改变，单独修复路径，不能每次启动都覆盖用户选择的帧生成后端。
    if (!edit_config(cfg.opti_ini(), [&](const std::string &text)
        {
            return set_ini_value(text, "Libraries", "OptiDllPath", utf8(cfg.opti_component));
        }))
        return false;

    const Path root = cfg.optiscaler.parent_path();
    const bool nested = root != cfg.opti_component;
    for (const auto &op : plan_optiscaler_runtime_sync(gpu.has_nvidia_rtx, nested, probe_payload(cfg)))
    {
        const Path source = cfg.payload / op.relative_source;
        const auto relative = Path(op.relative_dest).lexically_relative(L"OptiScaler");
        const Path dest = root / relative;
        if (!file_exists(source) || file_exists(dest))
            continue;
        std::error_code ec;
        std::filesystem::create_directories(dest.parent_path(), ec);
        if (ec || (!CopyFileW(source.c_str(), dest.c_str(), TRUE) && GetLastError() != ERROR_FILE_EXISTS))
            write_log("无法补齐 OptiScaler 运行库或许可 " + utf8(source) + " -> " + utf8(dest));
    }
    return true;
}

bool maintain_configs(const BootstrapConfig &cfg, const GpuPolicy &gpu)
{
    const auto &s = cfg.settings;
    const auto outcome = initialize_configurations(cfg, gpu);
    for (const auto &error : outcome.errors)
        write_log(error);
    if (!outcome.errors.empty())
        return false;
    if (outcome.should_clear_reset_flag && !clear_reset_request(cfg.plugin / L"config.ini"))
    {
        write_log("重置完成但无法清除 ResetConfigurations，请检查配置页是否正在保存。");
        return false;
    }
    if (s.enable_bridge && s.sync_bridge_config)
    {
        write_log("SyncBridgeConfig=1，覆盖超分、帧生成、DLSS-G、低延迟模式与后端、OSD、体积云、渲染精度。"
                  "如需保留 OSD 设置或 dynamic:<FPS>，请关闭同步。");
        if (!edit_config(cfg.bridge_ini(), [&](const std::string &text)
            {
                return apply_mutations(text, build_bridge_sync_mutations(s));
            }))
        {
            write_log("同步 Dx11FsrBridge.ini 失败。");
            return false;
        }
    }
    if (s.enable_optiscaler && !maintain_optiscaler(cfg, gpu))
    {
        write_log("修复 OptiScaler.ini 的 OptiDllPath 失败。");
        return false;
    }
    if (s.enable_texture_loader && !edit_config(cfg.texture_ini(), [&](const std::string &text)
        {
            return set_texture_loader_mods_dir(text, s.texture_loader_mod_path);
        }))
    {
        write_log("更新 TextureLoader.ini 的 mods_dir 失败。");
        return false;
    }
    return true;
}

SiblingFuFuState read_sibling(const Path &plugin)
{
    const Path sibling = plugin.parent_path() / L"FuFuPlugin";
    if (!file_exists(sibling / L"FufuLauncher.UnlockerIsland.dll"))
        return {};
    const auto text = read_file(sibling / L"config.ini");
    if (!text)
        write_log("FuFuPlugin 已安装，无法读取其配置，跳过冲突检查。");
    return { true, parse_fufu_config(text.value_or("")) };
}

DWORD bootstrap(HMODULE self_ref)
{
    const auto self = module_path(self_ref);
    const auto executable = module_path(nullptr);
    if (self.empty() || executable.empty())
        return ERROR_BAD_PATHNAME;
    const auto plugin = self.parent_path();
    const auto game = executable.parent_path();
    g_log_handle.store(CreateFileW((plugin / L"FSR-Bridge-Plugin.log").c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                   nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    write_log("FSR-Bridge-Plugin " + file_version(self));
    const auto manifest = read_file(plugin / L"config.ini");
    if (!manifest || manifest->empty())
    {
        write_log("插件 config.ini 缺失、为空或不可读。");
        return ERROR_INVALID_DATA;
    }
    const auto parsed = parse_plugin_settings(parse_fufu_config(*manifest));
    for (const auto &warning : parsed.warnings)
        write_log(warning);
    const auto cfg = resolve_paths(plugin, game, parsed.settings);
    const auto order = plan_load_order(cfg.settings);
    for (const auto id : order)
    {
        const auto &path = cfg.component(id);
        if (!file_exists(path) || GetModuleHandleW(path.filename().c_str()))
        {
            write_log("已启用的组件缺失或已加载 " + utf8(path));
            return ERROR_MOD_NOT_FOUND;
        }
    }

    // 2026-12-27：只有触发条件和代理检查均通过后，才允许初始化或重置游戏目录里的 ReShade 文件。
    constexpr DWORD k_poll_ms = 25;
    const auto ready = []()
    {
        return GetModuleHandleW(L"kernelbase.dll") != nullptr && GetModuleHandleW(L"WINTRUST.dll") != nullptr;
    };
    const auto sleep_step = []()
    {
        Sleep(k_poll_ms);
    };
    const auto result = wait_for_trigger_loop(ready, shutdown_requested, sleep_step, 30000, k_poll_ms, GetTickCount64);
    if (result != WaitResult::Ready)
    {
        if (result == WaitResult::TimedOut)
            write_log("等待 kernelbase.dll 和 WINTRUST.dll 就绪超时，停止加载。");
        return result == WaitResult::TimedOut ? ERROR_TIMEOUT : ERROR_CANCELLED;
    }
    if (shutdown_requested() || reject_game_directory_proxies(game))
        return ERROR_CANCELLED;

    const auto gpu = detect_gpu();
    write_log("GPU " + gpu.primary_name);
    if (!maintain_configs(cfg, gpu))
        return ERROR_WRITE_FAULT;

    std::string ini;
    if (cfg.settings.enable_bridge)
    {
        const auto text = read_file(cfg.bridge_ini());
        if (!text)
            write_log("无法读取 Dx11FsrBridge.ini，审计使用缺省值。");
        else
            ini = *text;
    }
    const auto effective = parse_effective_bridge_config(ini, cfg.settings);
    const auto warnings = audit_conflicts_and_runtime(cfg.settings, effective, gpu, probe_effective_runtime(cfg),
                                                       read_sibling(plugin));
    for (const auto &warning : warnings)
        write_log(warning);

    for (const auto id : order)
    {
        if (shutdown_requested())
            return ERROR_CANCELLED;
        const auto &path = cfg.component(id);
        if (GetModuleHandleW(path.filename().c_str()))
        {
            write_log("等待期间组件已被加载，停止重复加载 " + utf8(path));
            return ERROR_ALREADY_EXISTS;
        }
        if (id == ComponentId::ReShade && !prepare_reshade_game_configuration(cfg))
        {
            write_log("准备游戏目录的 ReShade 配置失败。");
            return ERROR_WRITE_FAULT;
        }
        // 各组件独立服务于游戏整个生命周期，工作线程只释放自己的引导模块引用。
        if (!LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
        {
            const DWORD error = GetLastError();
            write_log("加载失败 win32=" + std::to_string(error) + " " + utf8(path));
            return error;
        }
        write_log("已加载 " + utf8(path));
    }
    write_log("初始化完成。");
    return ERROR_SUCCESS;
}

DWORD WINAPI bootstrap_thread(void *context) noexcept
{
    const auto self_ref = static_cast<HMODULE>(context);
    DWORD exit_code = ERROR_GEN_FAILURE;
    try
    {
        exit_code = bootstrap(self_ref);
    }
    catch (...)
    {
        write_log("引导发生异常，已停止加载。");
    }
    close_log_handle_no_lock();
    FreeLibraryAndExitThread(self_ref, exit_code);
}

bool is_target_process() noexcept
{
    wchar_t path[32768] {};
    const DWORD length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path))
        return false;
    const auto *slash = std::wcsrchr(path, L'\\');
    const auto *name = slash ? slash + 1 : path;
    return _wcsicmp(name, L"YuanShen.exe") == 0 || _wcsicmp(name, L"GenshinImpact.exe") == 0;
}
} // namespace

BOOL WINAPI DllMain(HMODULE, DWORD reason, LPVOID)
{
    // 2026-12-27：MSVC /MT 静态 CRT 依赖线程附加和分离通知，不能调用 DisableThreadLibraryCalls。
    if (reason == DLL_PROCESS_ATTACH && is_target_process())
    {
        // 宿主可以在入口返回后释放自己的引用。先保活，再创建线程，避免卸载后继续执行。
        HMODULE self_ref = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&DllMain), &self_ref))
            return FALSE;
        const HANDLE worker = CreateThread(nullptr, 0, bootstrap_thread, self_ref, 0, nullptr);
        if (!worker)
        {
            FreeLibrary(self_ref);
            return FALSE;
        }
        CloseHandle(worker);
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        // 此处持有加载器锁。自引用保证正常卸载时工作线程已经退出引导逻辑。
        g_shutdown_requested.store(true, std::memory_order_release);
        close_log_handle_no_lock();
    }
    return TRUE;
}
