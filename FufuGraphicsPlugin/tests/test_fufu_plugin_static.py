"""宿主只按单行解析配置。发布检查从真实打包分支和工作流读取，不依赖相邻的宿主检出。"""

import codecs
import configparser
import json
from pathlib import Path
import re
import subprocess
import unittest

PLUGIN = Path(__file__).resolve().parents[1]
ROOT = PLUGIN.parent
LUA = ("Install-FufuPlugin.lua", "Install-FufuPlugin-Marketplace.lua")
WORKFLOW = ROOT / ".github/workflows/build-fufu-plugin.yml"


def load_workflow():
    text = WORKFLOW.read_text(encoding="utf-8")
    # PyYAML 和系统 Ruby 的 YAML 1.1 解析器都可能把未加引号的 on 当成布尔值。
    try:
        import yaml
    except ImportError:
        result = subprocess.run(
            ["ruby", "-ryaml", "-rjson", "-e", "puts JSON.generate(YAML.safe_load(STDIN.read))"],
            input=text, text=True, capture_output=True, check=True,
        )
        data = json.loads(result.stdout)
        if "true" in data:
            data["on"] = data.pop("true")
        return data
    data = yaml.safe_load(text)
    if True in data:
        data["on"] = data.pop(True)
    return data


def function_body(script, name):
    # 按脚本中顶层函数的零缩进右括号截断，防止别的分支或注释替缺少的断言兜底。
    match = re.search(rf"(?ms)^function {re.escape(name)}\s*\{{(.*?)^}}", script)
    if not match:
        raise AssertionError(f"缺少函数 {name}")
    return match[1]


class FufuContracts(unittest.TestCase):
    def test_t10_manifest(self):
        cmake = (ROOT / "Version.cmake").read_text(encoding="utf-8")
        versions = re.findall(r"(?m)^set\(FSR_SUITE_VERSION (\d+\.\d+\.\d+)\.\d+\)", cmake)
        self.assertEqual(len(versions), 1)
        config = configparser.ConfigParser(interpolation=None, delimiters=("=",))
        config.read_string((PLUGIN / "config.ini").read_text(encoding="utf-8-sig"))
        self.assertEqual(config["General"]["Version"], versions[0])
        self.assertEqual(config["General"]["File"], "FSR-Bridge-Plugin.dll")
        self.assertNotIn("GameVersion", config["General"])
        self.assertEqual(config["ResetConfigurations"]["Value"], "0")
        self.assertEqual(config["SyncBridgeConfig"]["Value"], "1")
        enums = {
            "UpscaleMode": "auto native ngx off",
            "FrameGenMode": "off auto native ngx",
            "DlssgMode": "2x 3x 4x 5x 6x dynamic",
            "LowLatencyMode": "off on boost",
            "LowLatencyBackend": "auto native ngx",
        }
        seen = set()
        for section in config.sections():
            if section == "General":
                continue
            with self.subTest(section=section):
                item = config[section]
                self.assertTrue(item["Name"] and item["Description"])
                self.assertIn(item["Type"], ("bool", "string", "enum"))
                value = item["Value"]
                if item["Type"] == "bool":
                    self.assertIn(value, ("0", "1"))
                if item["Type"] == "enum":
                    seen.add(section)
                    self.assertFalse(item.get("OptionsSource"))
                    self.assertEqual(len(item["Options"].splitlines()), 1)
                    choices = json.loads(item["Options"])
                    self.assertIsInstance(choices, list)
                    for choice in choices:
                        self.assertIsInstance(choice["Label"], str)
                        self.assertTrue(choice["Label"].strip())
                    values = [choice["Value"] for choice in choices]
                    self.assertEqual(values, enums[section].split())
                    self.assertIn(value, values)
        self.assertEqual(seen, set(enums))

    def test_t10_lua_security(self):
        # PluginVerifier.ValidateLuaSecurity 扫描整份文本（包括注释），长度按 .NET UTF-16 码元计算。
        blocked = (
            "os.execute", "io.popen", "dofile(", "loadfile(", "require(", "os.exit",
            "os.remove", "os.rename", "os.tmpname", "..\\\\", "../",
        )
        for name in LUA:
            with self.subTest(script=name):
                source = (PLUGIN / name).read_text(encoding="utf-8-sig")
                self.assertTrue(source.strip())
                self.assertLessEqual(len(source.encode("utf-16le")) // 2, 100_000)
                for pattern in blocked:
                    self.assertNotIn(pattern, source.lower())
                self.assertNotRegex(source, r"""\binstall\s*\.\s*write_config\b|\bVersion\s*=\s*["']""")
                self.assertNotRegex(source, r"\b(?:(?:error|assert)\s*\(|(?:os|io|string|table)\s*\.)")

    def test_t17_packaging(self):
        raw = (ROOT / "Build-OnlineInstaller.ps1").read_bytes()
        self.assertTrue(raw.startswith(codecs.BOM_UTF8))
        script = re.sub(r"(?m)^[ \t]*#.*$", "", raw.decode("utf-8-sig").replace("\r\n", "\n"))
        for switch in ("FufuOnly", "IncludeFufuPlugin"):
            self.assertIn("[switch]$" + switch, script)
        self.assertIn("$buildFufu = $FufuOnly -or $IncludeFufuPlugin", script)
        guard = re.search(r"(?ms)^if \(-not \$FufuOnly\) \{(.*?)^}", script[:script.index("function ")])
        self.assertIsNotNone(guard)
        self.assertIn("Test-Path -LiteralPath $guiInstallerExe", guard[1])
        self.assertEqual(script.count("Test-Path -LiteralPath $guiInstallerExe"), 1)
        cleanup = function_body(script, "Remove-DistArtifacts")
        self.assertIn("if (-not $FufuOnly) { $patterns += $script:fpsArtifactPatterns }", cleanup)
        self.assertIn("if ($buildFufu) { $patterns += $script:fufuArtifactPatterns }", cleanup)
        patterns = dict(re.findall(r"(?ms)^\$script:(fps|fufu)ArtifactPatterns = @\((.*?)^\)", script))
        self.assertEqual(set(re.findall(r"'([^']+)'", patterns["fufu"])), {
            "FSR-Bridge-Plugin.v*", r"github-release\FSR-Bridge-Plugin.v*", ".fufu-full-stage", ".fufu-github-stage",
        })
        self.assertNotRegex(patterns["fps"], r"(?i)FSR-Bridge-Plugin|fufu")
        self.assertEqual([name for name in re.findall(r"'([^']+)'", patterns["fps"])
                          if name.startswith("github-release")], [r"github-release\GenshinFSRBridge_v*"])
        self.assertNotIn("distOwnedDirectories", script)
        main = script[script.index("Remove-DistArtifacts -DistPath $dist"):]
        fps = re.search(r"(?ms)^if \(-not \$FufuOnly\) \{(.*?)^}", main)[1]
        fufu = re.search(r"(?ms)^if \(\$buildFufu\) \{(.*?)^}", main)[1]
        self.assertIn("Invoke-ReleaseSigning -Paths @($guiInstallerExe)", fps)
        self.assertIn("Build-FpsPackage", fps)
        self.assertNotRegex(main.replace(fps, ""), r"Build-FpsPackage|\$guiInstallerExe|SevenZip")
        self.assertIn("Build-FufuPlugin -Version $version", fufu)
        self.assertRegex(fufu, r"if \(-not \$GithubOnly\) \{\s*\$archives \+= Build-FufuPackage .* -LocalFull\s*}")
        self.assertIn("$archives += Build-FufuPackage -Version $version\n", fufu)
        self.assertNotIn("Build-Fufu", main.replace(fufu, ""))
        build = function_body(script, "Build-FufuPlugin")
        for token in ("-CertifyBuildDir $fufuBuild", ' -ne "$Version.0"', "Assert-FufuInstallerVersionSynced",
                      "Invoke-ReleaseSigning -Paths @($fufuDll)"):
            self.assertIn(token, build)
        package = function_body(script, "Build-FufuPackage")
        shared = function_body(script, "Copy-GraphicsPayload")
        self.assertNotRegex(package + shared, r"Assert-PackageSizeLimit|SevenZip|guiInstallerExe|FpsUnlocker")
        self.assertIn("Assert-PackageSizeLimit", function_body(script, "Build-FpsPackage"))
        self.assertIn("100000000", function_body(script, "Assert-PackageSizeLimit"))
        self.assertIn("if ($ForFufu) { $amdFiles += 'amd_fidelityfx_framegeneration_dx12.dll' }", shared)
        self.assertIn(r"payload\AMD\amd_fidelityfx_framegeneration_dx12.dll", package)
        self.assertIn("-RequireStreamline:$LocalFull", package)
        self.assertIn("if (-not $LocalFull) { Assert-GithubSafePackage -Path $stage }", package)
        self.assertIn("Assert-FufuZip -ArchivePath $pending -Required $required", package)
        self.assertIn("[IO.Compression.ZipFile]::OpenRead", function_body(script, "Assert-FufuZip"))
        safe = function_body(script, "Assert-GithubSafePackage")
        for token in ("-Recurse -File -Force", "nvngx_dlss*.dll", "sl.*.dll", "ReShade64.dll",
                      "amd_fidelityfx*_vk.dll", ".log", ".dmp", ".bak", "throw "):
            self.assertIn(token, safe)

    def test_t17_workflow(self):
        workflow = load_workflow()
        self.assertEqual(set(workflow["on"]), {"workflow_dispatch"})
        inputs = workflow["on"]["workflow_dispatch"]["inputs"]
        self.assertEqual(set(inputs), {"publish_release", "release_tag", "release_notes"})
        self.assertIs(inputs["publish_release"]["default"], False)
        jobs = workflow["jobs"]
        self.assertEqual(set(jobs), {"build", "publish"})
        build = jobs["build"]
        self.assertEqual(build["runs-on"], "windows-latest")
        steps = build["steps"]
        commands = "\n".join(step.get("run", "") for step in steps)
        commands = re.sub(r"(?m)^[ \t]*#.*$", "", commands)
        self.assertEqual(re.findall(r"(?m)^.*\./Build-OnlineInstaller\.ps1\s+-.*$", commands), [
            "./Build-OnlineInstaller.ps1 -Configuration Release -FufuOnly -GithubOnly",
        ])
        self.assertEqual(set(re.findall(r"Update-UpstreamComponents\.ps1 -Component (\w+)", commands)),
                         {"OptiScaler", "FfxSdk"})
        for token in ("FidelityFX-SDK-v2", "ffx_api_framegeneration_dx12.h", "Fetch-NgxHeaders.ps1 -Verify",
                      "third_party/streamline/sl.h", "microsoft.direct3d.directstorage.1.3.0.nupkg",
                      "Get-FileHash -LiteralPath $src -Algorithm SHA256", "$sha -ne $expected[$name]",
                      "Feedback.txt", "-DFUFU_BUILD_TESTS=ON", "--output-on-failure --no-tests=error",
                      "FufuPluginLogicTest", "FufuPathOrderTest", "FufuReshadeConfigTest", "Passed",
                      "DX11FSRBRIDGE_ENABLE_NGX=1", "DX11FSRBRIDGE_ENABLE_DLSSG=1", "DX11FSRBRIDGE_HAS_FFX_FRAMEGEN=1"):
            self.assertIn(token, commands)
        for name in ("dstorage.dll", "dstoragecore.dll"):
            self.assertRegex(commands, rf"'{re.escape(name)}'\s*=\s*'[0-9A-Fa-f]{{64}}'")
        verify = next(step["run"] for step in steps if step.get("id") == "verify")
        for token in ("dist/github-release/FSR-Bridge-Plugin.v*.zip", "ExtractToDirectory", "-Recurse -File -Force",
                      "nvngx_dlss*.dll", "sl.*.dll", "ReShade64.dll", "amd_fidelityfx_framegeneration_dx12.dll",
                      "amd_fidelityfx_upscaler_dx12.dll", "Package-Version.txt", "config.ini", "FSR-Bridge-Plugin.dll",
                      "Dx11FsrBridge.dll", "AntiPlayerMosaic.dll", "TextureLoader.dll", "VersionInfo.FileVersion",
                      '$actual -ne "$version.0"', "$configVersions[0] -ne $version", "[Text.Encoding]::Unicode",
                      "FbUpscaleBackend", "NgxRenderPreset", "NgxDlssgMode", "sl.interposer.dll",
                      "[Text.Encoding]::ASCII", "d3d12_proxy_fg runtime="):
            self.assertIn(token, verify)
        # 两个出口只能引用已回读的那份 ZIP 和两份安装脚本，禁止宽泛地上传 dist。
        self.assertEqual(build["outputs"]["archive"], "${{ steps.verify.outputs.archive }}")
        self.assertIn("archive=dist/github-release/$($archive.Name)", verify)
        publish = jobs["publish"]
        self.assertEqual(publish["needs"], "build")
        self.assertEqual(publish["if"], "inputs.publish_release")
        for job, action, key, archive in (
            (build, "actions/upload-artifact@", "path", "steps.verify.outputs.archive"),
            (publish, "softprops/action-gh-release@", "files", "needs.build.outputs.archive"),
        ):
            uploads = [step["with"][key] for step in job["steps"] if step.get("uses", "").startswith(action)]
            self.assertEqual(len(uploads), 1)
            self.assertEqual(set(uploads[0].splitlines()), {
                "${{ %s }}" % archive, *("FufuGraphicsPlugin/" + name for name in LUA),
            })


if __name__ == "__main__":
    unittest.main(verbosity=2)
