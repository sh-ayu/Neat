add_rules("mode.debug", "mode.release")
set_policy("package.requires_lock", true)

if is_plat("android") then
    -- Same preloader package definition as JavaChat-android, so the cached build is reused.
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

    add_requires("preloader", "fmt")
    target("Neat")
        set_kind("shared")
        set_languages("c++20")
        set_runtimes("c++_shared")
        add_files("src/*.cpp")
        add_packages("preloader", "fmt")
        add_includedirs("build/sdk")
        before_build(function(target)
            os.vrunv("python", {"scripts/prepare_sdk.py", target:pkg("preloader"):installdir(), "build/sdk/NeatModApi.hpp"})
        end)
        add_links("log", "dl")
        add_cxxflags("-Wall", "-Wextra", "-fexceptions")
        add_shflags("-Wl,-z,max-page-size=16384", "-Wl,--no-undefined")
        after_build(function(target)
            os.vrunv("python", {"scripts/package.py", target:targetfile(), get_config("ndk")})
            os.vrunv("python", {"scripts/verify.py", path.join(path.directory(target:targetfile()), "Neat.mcmod")})
        end)
else
    -- Host tests of the pure parts (camera math, health parsing, label text). No game needed.
    for _, name in ipairs({"ProjectionTest", "HealthReaderTest", "EnableFlagTest"}) do
        target(name)
            set_kind("binary")
            set_default(true)
            set_languages("c++20")
            add_includedirs("src")
            add_files("tests/" .. name .. ".cpp")
            -- `xmake test -P .` runs it; a non-zero exit fails the test.
            add_tests("default")
            if is_plat("windows") then
                add_cxflags("/W4", "/utf-8")
                add_defines("NOMINMAX", "_CRT_SECURE_NO_WARNINGS")
            else
                add_cxflags("-Wall", "-Wextra")
            end
    end
end
