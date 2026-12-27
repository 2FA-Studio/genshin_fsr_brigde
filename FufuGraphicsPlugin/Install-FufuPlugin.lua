-- 2026-12-27：宿主单独加载脚本，CoreModules.None 不提供模块加载器或标准库。
local plugin_id = "FSR-Bridge-Plugin"
local plugins_dir = install.get_plugins_dir()
local plugin_dir = plugins_dir .. "\\" .. plugin_id
local backup = plugin_dir .. "\\_install_backup"
local entry = "\\FSR-Bridge-Plugin.dll"
local upscaler = "\\amd_fidelityfx_upscaler_dx12.dll"
local framegen = "\\amd_fidelityfx_framegeneration_dx12.dll"
local required = {
    "\\config.ini",
    "\\payload\\Bridge\\Dx11FsrBridge.dll",
    "\\payload\\AMD" .. upscaler,
    "\\payload\\AMD" .. framegen,
    entry,
}

local function fail_install(msg)
    install.log(msg)
    install.show_notification("安装失败", msg, "error", 8000)
    -- ExecuteScriptCoreAsync 忽略返回值，必须在保护调用外触发运行时异常。
    local abort = false
    abort()
end

local function completed(action)
    -- LuaPluginInstaller.Api.Globals 的保护调用即使捕获异常也返回真，只能检查闭包是否执行到末尾。
    local done = false
    pcall(function()
        done = action() ~= false
    end)
    return done
end

local function missing_core(dir)
    for _, relative in ipairs(required) do
        if not install.file_exists(dir .. relative) then
            return "缺少必需文件 " .. relative
        end
    end
end

local function recovery_required()
    fail_install("上次安装未完成，请先手动恢复备份中的原文件并移走备份目录：" .. backup)
end

-- 取消任务后宿主会拒绝后续文件操作，遗留备份可能是原文件的唯一副本。
if install.dir_exists(backup) or install.file_exists(backup) then
    recovery_required()
end

local function download_package()
    local existed_before = install.file_exists(plugin_dir .. entry)
    local moved = {}
    local failure = "下载或校验插件时发生异常，请查看安装日志"
    local success = completed(function()
        if existed_before then
            -- PluginArchiveExtractor 仅覆盖同名文件。先移开旧核心，避免缺件由旧 DLL 冒充。
            install.create_dir(backup)
            for _, relative in ipairs(required) do
                if install.file_exists(plugin_dir .. relative) then
                    install.move_file(plugin_dir .. relative, backup .. relative)
                    moved[#moved + 1] = relative
                    if not install.file_exists(backup .. relative) then
                        return false
                    end
                end
            end
        end

        local result = install.download_plugin(plugin_id)
        if not result or not result.success then
            failure = "下载失败：" .. (result and result.error or "未收到下载结果")
            return
        end
        failure = missing_core(plugin_dir)
    end)

    if not success or failure then
        if existed_before then
            -- 先复制回原位，整组恢复完成前保留备份，避免中途失败只剩部分原件。
            if not completed(function()
                for _, relative in ipairs(moved) do
                    -- 宿主在复制源丢失时只记日志，不能据此清空其他原件。
                    if not install.file_exists(backup .. relative) then
                        return false
                    end
                    install.copy_file(backup .. relative, plugin_dir .. relative)
                    if not install.file_exists(plugin_dir .. relative) then
                        return false
                    end
                end
            end) then
                recovery_required()
            end
        elseif install.file_exists(plugin_dir .. entry) then
            -- 下载接口会补写清单，仅留下入口就可能被宿主磁盘检查误判为已安装。
            install.delete(plugin_dir .. entry)
        end
    end
    if existed_before then
        install.delete(backup)
    end
    if not success or failure then
        fail_install(failure)
    end
end

install.set_progress(0, "正在准备 FSR Bridge")
local package_path = plugins_dir .. "\\_local_test\\package.zip"
if install.file_exists(package_path) then
    -- 必须从空目录验证本次压缩包，不能让上次暂存的文件或已安装的文件补齐缺项。
    local staging = plugins_dir .. "\\_local_test\\staging"
    local failure = "无法解压本地插件，请查看安装日志"
    local success = completed(function()
        install.delete(staging)
        install.extract(package_path, staging)
        local missing = missing_core(staging)
        if missing then
            failure = missing
            return
        end
        install.extract(package_path, plugin_dir)
        failure = nil
    end)
    install.delete(staging)
    if not success or failure then
        fail_install(failure)
    end
else
    download_package()
end

local policy = plugin_dir .. "\\FSR4Policy.ini"
if install.file_exists(policy) then
    install.delete(policy)
end

local payload = plugin_dir .. "\\payload"
local opti_root = payload .. "\\OptiScaler"
local opti_component_dir
if install.file_exists(opti_root .. "\\OptiScaler.dll") then
    -- 与引导器 resolve_paths 一致，嵌套布局只有运行库下沉，配置始终紧邻主 DLL。
    opti_component_dir = opti_root
    local nested = opti_root .. "\\OptiScaler"
    if not install.file_exists(opti_root .. upscaler) and install.file_exists(nested .. upscaler) then
        opti_component_dir = nested
    end
    local ini = opti_root .. "\\OptiScaler.ini"
    local template = payload .. "\\default_config\\OptiScaler.ini"
    if not install.file_exists(ini) and install.file_exists(template) then
        install.copy_file(template, ini)
    end
    -- 帧生成运行库也供非 RTX 设备使用，保留组件目录已有的版本。
    local target = opti_component_dir .. framegen
    if not install.file_exists(target) then
        install.copy_file(payload .. "\\AMD" .. framegen, target)
    end
end

local warning
if system.gpu_matches_any({
    { vendor = "NVIDIA", family = "RTX", series = "20" },
    { vendor = "NVIDIA", family = "RTX", series = "30" },
    { vendor = "NVIDIA", family = "RTX", series = "40" },
    { vendor = "NVIDIA", family = "RTX", series = "50" },
}) then
    -- 原生模式也要检查运行库，只有向组件目录复制时才依赖 OptiScaler。
    local nvidia = payload .. "\\NVIDIA\\"
    local function sync_runtime(folder, name, subdir)
        local source = nvidia .. folder .. "\\" .. name
        if not install.file_exists(source) then
            install.log("缺少 NVIDIA 运行库：" .. source)
            warning = "请按安装说明将 nvngx_dlss.dll 放入 payload\\NVIDIA\\DLSS，"
                .. "将 nvngx_dlssg.dll 和五个 sl.*.dll 放入 payload\\NVIDIA\\Streamline。"
        elseif opti_component_dir then
            install.copy_file(source, opti_component_dir .. subdir .. name)
        end
    end

    sync_runtime("DLSS", "nvngx_dlss.dll", "\\")
    local license = nvidia .. "DLSS\\nvngx_dlss.license.txt"
    if opti_component_dir and install.file_exists(license) then
        install.copy_file(license, opti_component_dir .. "\\nvngx_dlss.license.txt")
    end
    sync_runtime("Streamline", "nvngx_dlssg.dll", "\\")
    for _, name in ipairs({
        "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "sl.reflex.dll", "sl.pcl.dll",
    }) do
        sync_runtime("Streamline", name, "\\streamline\\")
    end
end

install.set_progress(100, "安装完成")
if warning then
    install.log(warning)
    install.show_notification("安装完成，缺少 NVIDIA 运行库", warning, "warning", 10000)
else
    install.show_notification("安装成功", "FSR Bridge 已就绪", "success", 5000)
end
