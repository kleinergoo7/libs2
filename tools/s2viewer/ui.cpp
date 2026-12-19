// SPDX-License-Identifier: MIT
#include "ui.h"

#include <stb_easy_font.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace viewer {
namespace {

const char* kUiVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec2 position;
layout(location = 1) in vec4 color;
out vec4 v_color;
void main()
{
    gl_Position = vec4(position, 0.0, 1.0);
    v_color = color;
}
)GLSL";

const char* kUiFragmentShader = R"GLSL(
#version 330 core
in vec4 v_color;
out vec4 out_color;
void main()
{
    out_color = v_color;
}
)GLSL";

GLuint compile_shader(const GlFunctions& gl, GLenum type, const char* source)
{
    GLuint shader = gl.create_shader(type);
    gl.shader_source(shader, 1, &source, nullptr);
    gl.compile_shader(shader);
    GLint status = 0;
    gl.get_shader_iv(shader, GL_COMPILE_STATUS, &status);
    if (status == GL_FALSE) {
        char log[2048];
        GLsizei length = 0;
        gl.get_shader_info_log(shader, sizeof(log), &length, log);
        std::fprintf(stderr, "ui shader failed:\n%s\n", log);
        std::exit(1);
    }
    return shader;
}

} // namespace

void Ui::init(const GlFunctions& gl)
{
    gl_ = &gl;
    const GLuint vertex = compile_shader(gl, GL_VERTEX_SHADER, kUiVertexShader);
    const GLuint fragment = compile_shader(gl, GL_FRAGMENT_SHADER, kUiFragmentShader);
    program_ = gl.create_program();
    gl.attach_shader(program_, vertex);
    gl.attach_shader(program_, fragment);
    gl.link_program(program_);
    GLint link_status = 0;
    gl.get_program_iv(program_, GL_LINK_STATUS, &link_status);
    if (link_status == GL_FALSE) {
        char log[2048];
        GLsizei length = 0;
        gl.get_program_info_log(program_, sizeof(log), &length, log);
        std::fprintf(stderr, "ui program link failed:\n%s\n", log);
        std::exit(1);
    }
    gl.delete_shader(vertex);
    gl.delete_shader(fragment);

    gl.gen_vertex_arrays(1, &vao_);
    gl.bind_vertex_array(vao_);
    gl.gen_buffers(1, &vbo_);
    gl.bind_buffer(GL_ARRAY_BUFFER, vbo_);
    gl.vertex_attrib_pointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                            reinterpret_cast<const void*>(offsetof(Vertex, x)));
    gl.enable_vertex_attrib_array(0);
    gl.vertex_attrib_pointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                            reinterpret_cast<const void*>(offsetof(Vertex, r)));
    gl.enable_vertex_attrib_array(1);
    gl.bind_vertex_array(0);
}

void Ui::begin(int width, int height)
{
    width_ = width > 0 ? width : 1;
    height_ = height > 0 ? height : 1;
    vertices_.clear();
}

void Ui::push_vertex(float pixel_x, float pixel_y, float r, float g, float b, float a)
{
    Vertex vertex;
    vertex.x = pixel_x / static_cast<float>(width_) * 2.0f - 1.0f;
    vertex.y = 1.0f - pixel_y / static_cast<float>(height_) * 2.0f;
    vertex.r = r;
    vertex.g = g;
    vertex.b = b;
    vertex.a = a;
    vertices_.push_back(vertex);
}

void Ui::text(float x, float y, const std::string& text, float r, float g, float b, float scale)
{
    if (text.empty()) {
        return;
    }
    char mutable_text[1024];
    const size_t length = std::min(text.size(), sizeof(mutable_text) - 1);
    std::memcpy(mutable_text, text.data(), length);
    mutable_text[length] = '\0';

    // stb_easy_font emits quads of four 16-byte vertices (x, y, z, RGBA).
    unsigned char vertex_buffer[64 * 1024];
    unsigned char white[4] = {255, 255, 255, 255};
    const int quads = stb_easy_font_print(0, 0, mutable_text, white, vertex_buffer,
                                         static_cast<int>(sizeof(vertex_buffer)));
    for (int quad = 0; quad < quads; ++quad) {
        float corners[4][2];
        for (int corner = 0; corner < 4; ++corner) {
            const unsigned char* vertex = vertex_buffer + (quad * 4 + corner) * 16;
            float corner_x = 0;
            float corner_y = 0;
            std::memcpy(&corner_x, vertex, sizeof(corner_x));
            std::memcpy(&corner_y, vertex + sizeof(corner_x), sizeof(corner_y));
            corners[corner][0] = x + corner_x * scale;
            corners[corner][1] = y + corner_y * scale;
        }
        const int order[6] = {0, 1, 2, 0, 2, 3};
        for (int index : order) {
            push_vertex(corners[index][0], corners[index][1], r, g, b, 1.0f);
        }
    }
}

void Ui::panel(float x, float y, float width, float height, float r, float g, float b, float a)
{
    const float xs[6] = {x, x + width, x + width, x, x + width, x};
    const float ys[6] = {y, y, y + height, y, y + height, y + height};
    for (int i = 0; i < 6; ++i) {
        push_vertex(xs[i], ys[i], r, g, b, a);
    }
}

void Ui::end()
{
    if (vertices_.empty() || gl_ == nullptr) {
        return;
    }
    const GlFunctions& gl = *gl_;
    gl.use_program(program_);
    gl.bind_vertex_array(vao_);
    gl.bind_buffer(GL_ARRAY_BUFFER, vbo_);
    gl.buffer_data(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices_.size() * sizeof(Vertex)),
                   vertices_.data(), GL_DYNAMIC_DRAW);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    // Wireframe is a global polygon mode; keep it from turning HUD quads
    // into outlines.
    GLint polygon_mode[2] = {GL_FILL, GL_FILL};
    glGetIntegerv(GL_POLYGON_MODE, polygon_mode);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    gl.draw_arrays(GL_TRIANGLES, 0, static_cast<GLsizei>(vertices_.size()));
    glPolygonMode(GL_FRONT_AND_BACK, static_cast<GLenum>(polygon_mode[0]));
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);

    gl.bind_vertex_array(0);
    vertices_.clear();
}

} // namespace viewer
