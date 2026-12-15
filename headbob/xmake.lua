add_rules("mode.debug", "mode.release")

package("preloader")
    set_homepage("https://github.com/LiteLDev/preloader-android")
    set_description("Preloader Android")
    add_urls("https://github.com/LiteLDev/preloader-android.git")
    add_versions("main", "main")
    add_deps("cmake")
    on_install("android", function (package)
        import("package.tools.cmake").install(package)
    end)
package_end()

add_requires("preloader")
add_requires("nlohmann_json v3.11.3")
add_requires("fmt")

-- One .levipack per Minecraft build, like the root CameraOverhaul project.
-- The value pins the actor component offsets at compile time (World.hpp), so a
-- package can never use offsets from another game version.
option("mcver")
    set_default("1.26.70")
    set_values("1.26.62", "1.26.70")
    set_showmenu(true)
    set_description("Minecraft Bedrock version this .levipack targets")
option_end()

target("RealisticHeadBob")
    set_kind("shared")
    set_languages("c++20")
    set_strip("all")
    add_files("src/main.cpp", "src/core/**.cpp", "src/config/*.cpp", "src/launcher/*.cpp", "src/module/*.cpp")
    add_includedirs("include", {public = true})
    add_includedirs("src")
    add_packages("preloader", "nlohmann_json", "fmt")

    -- numeric game build id for the offset/version tables in the headers
    -- (no assert here: the xmake sandbox rejects it and the load would abort)
    local mcver = get_config("mcver") or "1.26.70"
    local build_ids = { ["1.26.62"] = 12662, ["1.26.70"] = 12670 }
    add_defines("HEADBOB_TARGET_BUILD=" .. (build_ids[mcver] or 12670))

    if is_plat("android") then
        add_cxflags("-fPIC", "-Oz", "-ffunction-sections", "-fdata-sections", "-flto", "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fmerge-all-constants", "-fno-stack-protector", "-fexceptions", "-w", "-fvisibility=hidden")
        add_cxxflags("-fno-rtti", "-fvisibility-inlines-hidden")
        add_shflags("-Wl,--gc-sections", "-Wl,--icf=all", "-flto", "-Wl,--hash-style=gnu", "-Wl,-z,max-page-size=16384")
        add_links("android", "log", "EGL")
    end

    after_build(function (target)
        if not target:is_plat("android") then return end
        import("lib.detect.find_tool")
        local python = find_tool("python3") or find_tool("python")
        local args = {}
        if not python then
            python = find_tool("py")
            if python then table.insert(args, "-3") end
        end
        assert(python, "Python 3 is required to package RealisticHeadBob.levipack")
        table.insert(args, path.join(os.projectdir(), "scripts", "package_levipack.py"))
        table.insert(args, "--library")
        table.insert(args, target:targetfile())
        table.insert(args, "--icon")
        table.insert(args, path.join(os.projectdir(), "assets", "icon.png"))
        table.insert(args, "--version-header")
        table.insert(args, path.join(os.projectdir(), "include", "cameraoverhaul", "Version.hpp"))
        table.insert(args, "--minecraft-version")
        table.insert(args, mcver)
        table.insert(args, "--output")
        table.insert(args, path.join(target:targetdir(), "RealisticHeadBob-" .. mcver .. ".levipack"))
        os.vrunv(python.program, args)
    end)
