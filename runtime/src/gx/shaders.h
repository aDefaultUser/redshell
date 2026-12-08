#pragma once

// GLSL sources of the GX pipeline and their compilation to SPIR-V with shaderc.

#include <cstdint>
#include <initializer_list>
#include <string>
#include <vector>

namespace redshell::gx {

enum class ShaderStage { Vertex, Fragment };

// The pass-through vertex shader (XF runs on the CPU) and the TEV uber-shader
// (variants: DUAL_SOURCE, ZTEX, ALPHA_TEST).
const char* vertex_shader_source();
const char* fragment_shader_source();
// The EFB copy pass: a covering triangle and the filtering/encoding fragment shader.
const char* copy_vertex_shader_source();
const char* copy_fragment_shader_source();
const char* fill_fragment_shader_source();

// Compiles GLSL 450 to SPIR-V with the given macros defined; empty with `error` set on failure.
std::vector<uint32_t> compile_glsl(const std::string& source, ShaderStage stage, const char* name,
                                   std::string* error, std::initializer_list<const char*> defines = {});

}  // namespace redshell::gx
