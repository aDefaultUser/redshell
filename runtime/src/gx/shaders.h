#pragma once

// GLSL sources of the GX pipeline and their compilation to SPIR-V with shaderc.

#include <cstdint>
#include <string>
#include <vector>

namespace redshell::gx {

enum class ShaderStage { Vertex, Fragment };

// The pass-through vertex shader (XF runs on the CPU) and the TEV uber-shader.
const char* vertex_shader_source();
const char* fragment_shader_source();

// Compiles GLSL 450 to SPIR-V; empty with `error` set on failure.
std::vector<uint32_t> compile_glsl(const std::string& source, ShaderStage stage, const char* name,
                                   std::string* error);

}  // namespace redshell::gx
