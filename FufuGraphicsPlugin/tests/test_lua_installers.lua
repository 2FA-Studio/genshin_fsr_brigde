-- 2026-12-27：按 LuaPluginInstaller.Pipeline 的 CoreModules.None 隔离脚本，测试工具仅留在外层。
local root = "C:\\FufuLauncher\\Plugins"
local id = "FSR-Bridge-Plugin"
local plugin = root .. "\\" .. id
local archive = root .. "\\_local_test\\package.zip"
local staging = root .. "\\_local_test\\staging"
local entry = "\\" .. id .. ".dll"
local config = "\\config.ini"
local bridge = "\\payload\\Bridge\\Dx11FsrBridge.dll"
local upscaler = "\\amd_fidelityfx_upscaler_dx12.dll"
local framegen = "\\amd_fidelityfx_framegeneration_dx12.dll"
local amd = "\\payload\\AMD"
local opti = "\\payload\\OptiScaler"
local ini = opti .. "\\OptiScaler.ini"
local template = "\\payload\\default_config\\OptiScaler.ini"
local policy = "\\FSR4Policy.ini"
local dlss = "\\payload\\NVIDIA\\DLSS\\"
local streamline = "\\payload\\NVIDIA\\Streamline\\"
local sl_names = { "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "sl.reflex.dll", "sl.pcl.dll" }

local function core(label)
    return {
        [entry] = label .. " entry",
        [config] = "[General]\nFile = " .. id .. ".dll\nName = " .. label .. "\n",
        [bridge] = label .. " bridge",
        [amd .. upscaler] = label .. " upscaler",
        [amd .. framegen] = label .. " framegen",
    }
end

local function under(path, dir)
    return string.sub(path, 1, #dir + 1) == dir .. "\\"
end

-- 此处只需仿真夹具中唯一的顶层 DLL 和 General 段。宿主补写 File 后仍需独立检查入口。
local function ensure_config_file_entry(files, dll)
    local text = files[plugin .. config]
    if not text and not files[plugin .. entry] then
        return
    end
    text = text or "[General]\nName = " .. id .. "\n"
    if not string.match(text, "\nFile%s*=%s*%S") and (dll or files[plugin .. entry]) then
        files[plugin .. config] = text .. "File = " .. (dll or id .. ".dll") .. "\n"
    end
end

local function installed(files)
    local text = files[plugin .. config]
    if not text then
        return false
    end
    local dll = text:match("\nFile%s*=%s*([^\r\n]+)")
    return not dll or files[plugin .. "\\" .. dll] ~= nil
end

local function execute(mode, package, existing, rtx)
    local files, dirs, logs, notices, extractions = {}, {}, {}, {}, {}
    local download_count, writes = 0, 0
    local function unpack_into(dir, contents)
        dirs[dir] = true
        for name, data in pairs(contents) do
            files[dir .. name] = data
        end
    end
    if next(existing) then
        unpack_into(plugin, existing)
    end
    if mode.local_zip then
        files[archive] = "zip"
        -- 用旧核心污染暂存目录，若未先清空，缺件用例会被错误放行。
        unpack_into(staging, core("stale"))
    end
    local function checked(path)
        assert(under(path, root) and not string.find(path, "..", 1, true), "非法插件路径 " .. path)
        return path
    end

    local install = {}
    function install.get_plugins_dir()
        return root
    end
    function install.file_exists(path)
        return files[checked(path)] ~= nil
    end
    function install.dir_exists(path)
        return dirs[checked(path)] == true
    end
    function install.create_dir(path)
        dirs[checked(path)] = true
    end
    function install.delete(path)
        checked(path)
        for _, items in ipairs({ files, dirs }) do
            for name in pairs(items) do
                if name == path or under(name, path) then
                    items[name] = nil
                end
            end
        end
    end
    function install.copy_file(src, dst)
        checked(src)
        checked(dst)
        if files[src] then
            files[dst] = files[src]
        end
    end
    function install.move_file(src, dst)
        install.copy_file(src, dst)
        files[src] = nil
    end
    function install.extract(src, dst)
        assert(checked(src) == archive and files[src])
        extractions[#extractions + 1] = checked(dst)
        unpack_into(dst, package)
    end
    function install.download_plugin(plugin_id)
        assert(plugin_id == id)
        download_count = download_count + 1
        -- 宿主覆盖解压，同名文件更新，包中缺失的文件会保留旧版。
        unpack_into(plugin, package)
        ensure_config_file_entry(files)
        return { success = true, error = "" }
    end
    function install.log(message)
        logs[#logs + 1] = message
    end
    function install.show_notification(title, message, kind, duration)
        assert(type(title) == "string" and type(message) == "string" and duration > 0)
        notices[kind] = message
    end
    function install.set_progress(percent, message)
        assert(percent >= 0 and percent <= 100 and type(message) == "string")
    end
    function install.write_config()
        writes = writes + 1
    end
    local function gpu_matches_any(rules)
        for _, rule in ipairs(rules) do
            if rtx and rule.vendor == "NVIDIA" and rule.family == "RTX" and rule.series == "40" then
                return true
            end
        end
        return false
    end

    local env = {
        install = install,
        system = { gpu_matches_any = gpu_matches_any },
        tostring = tostring,
        print = install.log,
        pcall = function(action)
            -- 宿主记录异常但总是返回真，直接暴露原生保护调用会掩盖脚本错误。
            local ok, err = pcall(action)
            if not ok then
                install.log(tostring(err))
            end
            return true
        end,
    }
    -- 宿主自行注入这两个迭代器，不能借助外层的 next 或任意其他全局符号。
    assert(load([[
        function ipairs(t)
            local i = 0
            return function()
                i = i + 1
                if t[i] ~= nil then
                    return i, t[i]
                end
            end, t, 0
        end
        function pairs(t)
            return next, t, nil
        end
    ]], "LuaPluginInstaller.Pipeline", "t", env))()
    local script = assert(loadfile("FufuGraphicsPlugin/" .. mode.script, "t", env))
    -- 仅隔离全局表还会通过字符串元表泄漏标准库方法，退出脚本后立即恢复测试进程的元表。
    local string_meta = debug.getmetatable("")
    debug.setmetatable("", nil)
    local ok, err = pcall(function()
        script()
        if not mode.local_zip then
            ensure_config_file_entry(files, id .. ".dll")
        end
    end)

    debug.setmetatable("", string_meta)
    assert(writes == 0)
    if mode.local_zip then
        assert(download_count == 0 and extractions[1] == staging)
        assert(#extractions == (ok and 2 or 1) and (not ok or extractions[2] == plugin))
        assert(not dirs[staging] and files[archive])
        for path in pairs(files) do
            assert(not under(path, staging))
        end
    else
        assert(download_count == 1 and #extractions == 0)
    end
    return {
        ok = ok, err = err, files = files, notices = notices, log = table.concat(logs, "\n"),
        on_disk = installed(files),
    }
end

-- T9 的两种布局中分别验证首次初始化和升级保留，避免有旧配置时掩盖初始化错误。
local function check_rtx(mode, nested, with_nvidia)
    local component = nested and opti .. "\\OptiScaler" or opti
    local package = core("new")
    package[opti .. "\\OptiScaler.dll"] = "OptiScaler"
    package[component .. upscaler] = "component marker"
    package[template] = "default"
    if with_nvidia then
        package[dlss .. "nvngx_dlss.dll"] = "dlss"
        package[dlss .. "nvngx_dlss.license.txt"] = "license"
        package[streamline .. "nvngx_dlssg.dll"] = "dlssg"
        for _, name in ipairs(sl_names) do
            package[streamline .. name] = name
        end
    end
    local old = nested and core("old") or {}
    if nested then
        old[ini] = "user"
        old[policy] = "legacy"
    end
    if not with_nvidia then
        old[component .. framegen] = "user framegen"
    end

    local result = execute(mode, package, old, true)
    assert(result.ok, result.err)
    local files = result.files
    assert(result.on_disk and files[plugin .. config] == package[config] and not files[plugin .. policy])
    assert(files[plugin .. ini] == (old[ini] or package[template]))
    local dest = plugin .. component
    assert(files[dest .. framegen] == (old[component .. framegen] or package[amd .. framegen]))
    if with_nvidia then
        assert(result.notices.success and not result.notices.warning)
        assert(files[dest .. "\\nvngx_dlss.dll"] == "dlss")
        assert(files[dest .. "\\nvngx_dlss.license.txt"] == "license")
        assert(files[dest .. "\\nvngx_dlssg.dll"] == "dlssg")
        for _, name in ipairs(sl_names) do
            assert(files[dest .. "\\streamline\\" .. name] == name)
            assert(not files[dest .. "\\" .. name])
        end
    else
        local warning = assert(result.notices.warning)
        assert(warning:find("NVIDIA\\DLSS", 1, true) and warning:find("NVIDIA\\Streamline", 1, true))
        assert(result.log:find("nvngx_dlss.dll", 1, true) and result.log:find("nvngx_dlssg.dll", 1, true))
        for _, name in ipairs(sl_names) do
            assert(result.log:find(name, 1, true))
        end
    end
    assert(not result.notices.error)
end

local function check_amd(mode)
    local result = execute(mode, core("new"), {}, false)
    assert(result.ok, result.err)
    assert(result.on_disk and result.notices.success and not result.notices.error and not result.notices.warning)
    for path in pairs(result.files) do
        assert(not under(path, plugin .. opti))
    end
end

-- T13 要同时验证异常和磁盘状态，不能让宿主清理目录的兜底操作掩盖脚本缺陷。
local function check_failure(mode, missing, upgrade)
    local package = core("new")
    package[missing] = nil
    -- 让下载接口补写 File，确保入口清理能抵御宿主的清单修复。
    if not mode.local_zip then
        package[config] = "[General]\nName = new\n"
    end
    local old = {}
    if upgrade then
        old = core("old")
        old[ini] = "user"
        old[policy] = "legacy"
    end
    local result = execute(mode, package, old, false)
    assert(not result.ok and tostring(result.err):find("call a boolean", 1, true), result.err)
    assert(result.notices.error and result.notices.error:find(missing, 1, true))
    assert(result.log:find(missing, 1, true) and not result.notices.success)
    if upgrade then
        assert(result.on_disk)
        for name, value in pairs(old) do
            assert(result.files[plugin .. name] == value, "旧文件损坏 " .. name)
        end
    else
        assert(not result.on_disk and not result.files[plugin .. entry])
        if not mode.local_zip then
            assert(result.files[plugin .. config]:find("File = " .. id .. ".dll", 1, true))
        end
    end
    for path in pairs(result.files) do
        if under(path, plugin) and (mode.local_zip or upgrade) then
            assert(old[path:sub(#plugin + 1)], "失败后残留文件 " .. path)
        end
    end
end

for _, mode in ipairs({
    { script = "Install-FufuPlugin.lua", local_zip = true },
    { script = "Install-FufuPlugin.lua" },
    { script = "Install-FufuPlugin-Marketplace.lua" },
}) do
    check_rtx(mode, false, true)
    check_rtx(mode, true, true)
    check_rtx(mode, false, false)
    check_amd(mode)
    check_failure(mode, bridge, false)
    check_failure(mode, amd .. framegen, false)
    check_failure(mode, bridge, true)
    print("T9 / T13 通过 " .. mode.script .. (mode.local_zip and " 本地解压" or " 下载"))
end
