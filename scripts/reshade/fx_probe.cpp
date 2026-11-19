#include "fx_builtin.h"
#include "fx_compile.h"
#include "fx_preset.h"
#include "fx_texture.h"

#include <algorithm>
#include <iostream>

using reshadefx::shader_type;
static constexpr ls::reshade::FxCompileOptions options{1920, 1080, 60000, 1, 28, 8};

static int probe(const std::filesystem::path& path) {
    if (path == "--builtins") {
        using namespace ls::reshade;
        std::string error;
        const auto fx = compile_builtin_fx(mkwvk::reshade::color_fx, options, error);
        if (!fx) {
            std::cerr << error;
            return 1;
        }
        for (const auto* text : mkwvk::reshade::color_presets) {
            const auto preset = parse_preset(text, error);
            if (!preset || preset->techniques.size() != 1 || fx->module.techniques.size() != 1 ||
                fx->module.techniques[0].name != preset->techniques[0].name || fx->shaders.size() != 2 ||
                fx->module.uniforms.size() != 2 || fx->module.techniques[0].passes.size() != 1) return 1;
            const auto section = preset->shader_options.find(preset->techniques[0].shader);
            if (section == preset->shader_options.end()) return 1;
            for (const auto& uniform : fx->module.uniforms) if (!section->second.contains(uniform.name)) return 1;
        }
        return 0;
    }
    if (path.extension() == ".png") {
        std::string diagnostics;
        const auto pixels = ls::reshade::load_png(path.parent_path(), path.filename(), diagnostics);
        if (!pixels) {
            std::cerr << diagnostics;
            return 1;
        }
        std::cout << pixels->width << 'x' << pixels->height;
        for (auto i : pixels->rgba) std::cout << ' ' << unsigned(i);
        std::cout << '\n';
        return 0;
    }
    if (path.extension() == ".ini") {
        std::string diagnostics;
        const auto preset = ls::reshade::load_preset(path.parent_path(), path.filename(), diagnostics);
        if (!preset) {
            std::cerr << diagnostics << '\n';
            return 1;
        }
        for (const auto& t : preset->techniques) std::cout << t.name << '@' << t.shader << '\n';
        for (const auto& [key, value] : ls::reshade::preset_definitions(*preset, "one.fx"))
            std::cout << key << '=' << value << '\n';
        for (const auto& [key, value] : preset->shader_options.at("one.fx"))
            if (key != "PreprocessorDefinitions") std::cout << key << '=' << value << '\n';
        return 0;
    }
    const std::filesystem::path includes[] = {path.parent_path()};
    std::string diagnostics;
    const auto effect = ls::reshade::compile_fx(path, includes, options, diagnostics);
    std::cerr << diagnostics;
    if (!effect) return 1;

    const auto has_shader = [&](const std::string& name, shader_type stage) {
        return std::ranges::any_of(effect->shaders, [&](const auto& shader) {
            return shader.name == name && shader.stage == stage && shader.spirv.size() > 5 &&
                   shader.spirv.front() == 0x07230203;
        });
    };

    for (const auto& technique : effect->module.techniques) {
        std::cout << "technique " << technique.name << ' ' << technique.passes.size() << '\n';
        for (const auto& pass : technique.passes) {
            const bool valid = pass.cs_entry_point.empty()
                ? has_shader(pass.vs_entry_point, shader_type::vertex) && has_shader(pass.ps_entry_point, shader_type::pixel)
                : has_shader(pass.cs_entry_point, shader_type::compute);
            if (!valid) {
                std::cerr << "Missing SPIR-V entry point for " << technique.name << '\n';
                return 1;
            }
            std::cout << "bindings " << pass.texture_bindings.size() << ' ' << pass.sampler_bindings.size() << '\n';
        }
    }
    for (const auto& uniform : effect->module.uniforms) std::cout << "uniform " << uniform.name << '\n';
    for (const auto& texture : effect->module.textures) std::cout << "texture " << texture.name << '\n';
    return 0;
}

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc != 2) {
        std::cerr << "Usage: fx_probe <effect.fx>\n";
        return 2;
    }
    return probe(argv[1]);
}
