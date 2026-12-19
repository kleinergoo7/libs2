// SPDX-License-Identifier: MIT
#include "gl_loader.h"

#include <cstdio>
#include <cstdlib>

namespace viewer {

void GlFunctions::load()
{
    gen_vertex_arrays = load_gl<PFNGLGENVERTEXARRAYS>("glGenVertexArrays");
    bind_vertex_array = load_gl<PFNGLBINDVERTEXARRAY>("glBindVertexArray");
    delete_vertex_arrays = load_gl<PFNGLDELETEVERTEXARRAYS>("glDeleteVertexArrays");
    gen_buffers = load_gl<PFNGLGENBUFFERSPROC>("glGenBuffers");
    bind_buffer = load_gl<PFNGLBINDBUFFERPROC>("glBindBuffer");
    buffer_data = load_gl<PFNGLBUFFERDATAPROC>("glBufferData");
    delete_buffers = load_gl<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
    create_shader = load_gl<PFNGLCREATESHADERPROC>("glCreateShader");
    shader_source = load_gl<PFNGLSHADERSOURCEPROC>("glShaderSource");
    compile_shader = load_gl<PFNGLCOMPILESHADERPROC>("glCompileShader");
    get_shader_iv = load_gl<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    get_shader_info_log = load_gl<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    delete_shader = load_gl<PFNGLDELETESHADERPROC>("glDeleteShader");
    create_program = load_gl<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    attach_shader = load_gl<PFNGLATTACHSHADERPROC>("glAttachShader");
    link_program = load_gl<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    get_program_iv = load_gl<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    get_program_info_log = load_gl<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    use_program = load_gl<PFNGLUSEPROGRAMPROC>("glUseProgram");
    delete_program = load_gl<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
    get_uniform_location = load_gl<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
    uniform_matrix4fv = load_gl<PFNGLUNIFORMMATRIX4FVPROC>("glUniformMatrix4fv");
    vertex_attrib_pointer = load_gl<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    enable_vertex_attrib_array = load_gl<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    active_texture = load_gl<PFNGLACTIVETEXTUREPROC>("glActiveTexture");
    gen_textures = load_gl<PFNGLGENTEXTURESPROC>("glGenTextures");
    delete_textures = load_gl<PFNGLDELETETEXTURESPROC>("glDeleteTextures");
    generate_mipmap = load_gl<PFNGLGENERATEMIPMAPPROC>("glGenerateMipmap");
    uniform1i = load_gl<PFNGLUNIFORM1IPROC>("glUniform1i");
    uniform3f = load_gl<PFNGLUNIFORM3FPROC>("glUniform3f");
    uniform1f = load_gl<PFNGLUNIFORM1FPROC>("glUniform1f");
    uniform4f = load_gl<PFNGLUNIFORM4FPROC>("glUniform4f");
    draw_arrays = load_gl<PFNGLDRAWARRAYSPROC>("glDrawArrays");
}

} // namespace viewer
