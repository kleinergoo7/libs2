// SPDX-License-Identifier: MIT
// Immediate-mode 2D overlay for HUD text and panels.
#pragma once

#include "gl_loader.h"

#include <string>
#include <vector>

namespace viewer {

// Draws text (bitmap quads from stb_easy_font) and solid panels in pixel
// coordinates with the origin at the top-left corner.
class Ui {
public:
    void init(const GlFunctions& gl);
    void begin(int width, int height);
    // `scale` multiplies the 10 px bitmap font (2 = readable at 800p).
    void text(float x, float y, const std::string& text, float r, float g, float b, float scale = 2.0f);
    // Filled rectangle, useful as a backing panel for text.
    void panel(float x, float y, float width, float height, float r, float g, float b, float a = 0.85f);
    void end();

private:
    struct Vertex {
        float x = 0;
        float y = 0;
        float r = 0;
        float g = 0;
        float b = 0;
        float a = 0;
    };

    void push_vertex(float pixel_x, float pixel_y, float r, float g, float b, float a);

    const GlFunctions* gl_ = nullptr;
    GLuint program_ = 0;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    int width_ = 1;
    int height_ = 1;
    std::vector<Vertex> vertices_;
};

} // namespace viewer
