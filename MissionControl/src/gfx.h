// OpenGL 3.3 loader, shaders and procedural UI textures
#pragma once
#include "common.h"
#include <GL/gl.h>

typedef ptrdiff_t GLsizeiptr_; typedef ptrdiff_t GLintptr_; typedef char GLchar_;
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_TEXTURE0 0x84C0
#define GL_BGRA 0x80E1

#define GLFN(ret, name, args) typedef ret (APIENTRY *PFN_##name) args; static PFN_##name name = nullptr;
GLFN(GLuint, glCreateShader, (GLenum))
GLFN(void, glShaderSource, (GLuint, GLsizei, const GLchar_* const*, const GLint*))
GLFN(void, glCompileShader, (GLuint))
GLFN(void, glGetShaderiv, (GLuint, GLenum, GLint*))
GLFN(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, GLchar_*))
GLFN(GLuint, glCreateProgram, (void))
GLFN(void, glAttachShader, (GLuint, GLuint))
GLFN(void, glLinkProgram, (GLuint))
GLFN(void, glGetProgramiv, (GLuint, GLenum, GLint*))
GLFN(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, GLchar_*))
GLFN(void, glDeleteShader, (GLuint))
GLFN(void, glUseProgram, (GLuint))
GLFN(GLint, glGetUniformLocation, (GLuint, const GLchar_*))
GLFN(void, glUniform1i, (GLint, GLint))
GLFN(void, glUniform1f, (GLint, GLfloat))
GLFN(void, glUniform2f, (GLint, GLfloat, GLfloat))
GLFN(void, glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat))
GLFN(void, glGenVertexArrays, (GLsizei, GLuint*))
GLFN(void, glBindVertexArray, (GLuint))
GLFN(void, glGenBuffers, (GLsizei, GLuint*))
GLFN(void, glBindBuffer, (GLenum, GLuint))
GLFN(void, glBufferData, (GLenum, GLsizeiptr_, const void*, GLenum))
GLFN(void, glBufferSubData, (GLenum, GLintptr_, GLsizeiptr_, const void*))
GLFN(void, glEnableVertexAttribArray, (GLuint))
GLFN(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void*))
GLFN(void, glGenerateMipmap, (GLenum))
GLFN(void, glActiveTexture, (GLenum))

inline void load_gl_functions() {
#define LOAD(n) n = (PFN_##n)wglGetProcAddress(#n)
    LOAD(glCreateShader); LOAD(glShaderSource); LOAD(glCompileShader); LOAD(glGetShaderiv); LOAD(glGetShaderInfoLog);
    LOAD(glCreateProgram); LOAD(glAttachShader); LOAD(glLinkProgram); LOAD(glGetProgramiv); LOAD(glGetProgramInfoLog);
    LOAD(glDeleteShader); LOAD(glUseProgram); LOAD(glGetUniformLocation); LOAD(glUniform1i); LOAD(glUniform1f);
    LOAD(glUniform2f); LOAD(glUniform4f); LOAD(glGenVertexArrays); LOAD(glBindVertexArray); LOAD(glGenBuffers);
    LOAD(glBindBuffer); LOAD(glBufferData); LOAD(glBufferSubData); LOAD(glEnableVertexAttribArray);
    LOAD(glVertexAttribPointer); LOAD(glGenerateMipmap); LOAD(glActiveTexture);
#undef LOAD
}

// ── GLSL (identical to the Python version; `half` renamed `hs` because it is a reserved word) ──
static const char* CARD_VERT = R"(
#version 330 core
layout(location=0) in vec2 aPos;
layout(location=1) in vec2 aUV;
out vec2 vUV;
uniform vec2 uScreen;
void main(){
    vec2 ndc = aPos/uScreen*2.0-1.0;
    ndc.y = -ndc.y;
    gl_Position = vec4(ndc,0,1);
    vUV = aUV;
}
)";
static const char* CARD_FRAG = R"(
#version 330 core
in  vec2 vUV;
out vec4 fragColor;
uniform sampler2D uTex;
uniform int       uHasTex;
uniform vec2      uSize;
uniform float     uRadius;
uniform float     uFlat;
uniform float     uHover;
uniform float     uAlpha;
uniform vec4      uBg;
float squircleSDF(vec2 p, vec2 hs, float r){
    vec2 q = abs(p)-hs+r;
    return length(max(q,0.0))-r;
}
void main(){
    vec2 hs = uSize*0.5;
    vec2 p  = (vUV-0.5)*uSize;
    float sdf = squircleSDF(p, hs, uRadius);
    float aa  = length(vec2(dFdx(sdf),dFdy(sdf)));
    float mask = 1.0-smoothstep(-aa, aa, sdf);
    if(mask<0.001) discard;
    vec4 col = (uHasTex==1) ? texture(uTex, vec2(vUV.x, 1.0-vUV.y)) : uBg;
    float rim = smoothstep(-aa, aa, sdf+1.5);
    col.rgb = mix(col.rgb, vec3(1.0), rim*0.07*(1.0-uFlat));
    if(uHover>0.0){
        float edgeDist = abs(sdf + 1.5);
        float g = smoothstep(3.0, 0.0, edgeDist);
        col.rgb = mix(col.rgb, vec3(0.04,0.52,1.0), g * uHover * 0.85);
    }
    fragColor = vec4(col.rgb, col.a*mask*uAlpha);
}
)";
static const char* BG_VERT = R"(
#version 330 core
layout(location=0) in vec2 aPos;
layout(location=1) in vec2 aUV;
out vec2 vUV;
void main(){
    gl_Position = vec4(aPos,0,1);
    vUV = aUV;
}
)";
static const char* BG_FRAG = R"(
#version 330 core
in  vec2 vUV;
out vec4 fragColor;
uniform sampler2D uTex;
uniform float uAlpha;
uniform float uDark;
void main(){
    vec4 c = texture(uTex, vec2(vUV.x, 1.0-vUV.y));
    float lum = dot(c.rgb,vec3(0.299,0.587,0.114));
    c.rgb = mix(c.rgb,vec3(lum),uDark*0.25);
    c.rgb *= 1.0-uDark*0.5;
    fragColor = vec4(c.rgb,uAlpha);
}
)";
static const char* OVERLAY_FRAG = R"(
#version 330 core
in  vec2 vUV;
out vec4 fragColor;
uniform sampler2D uTex;
uniform float uAlpha;
void main(){
    vec4 c = texture(uTex, vec2(vUV.x, 1.0-vUV.y));
    fragColor = vec4(c.rgb, c.a * uAlpha);
}
)";

inline GLuint compile_program(const char* vs, const char* fs) {
    auto mk = [](GLenum type, const char* src) {
        GLuint s = glCreateShader(type); glShaderSource(s, 1, &src, nullptr); glCompileShader(s);
        GLint ok = 0; glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) { char log[2048]; glGetShaderInfoLog(s, 2048, nullptr, log); dlog(std::string("shader error: ") + log); }
        return s; };
    GLuint v = mk(GL_VERTEX_SHADER, vs), f = mk(GL_FRAGMENT_SHADER, fs), p = glCreateProgram();
    glAttachShader(p, v); glAttachShader(p, f); glLinkProgram(p);
    GLint ok = 0; glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[2048]; glGetProgramInfoLog(p, 2048, nullptr, log); dlog(std::string("link error: ") + log); }
    glDeleteShader(v); glDeleteShader(f); return p;
}
struct Tex { GLuint id = 0; int w = 0, h = 0; };

inline GLuint upload_texture(const Image& im) {      // mipmapped (like _upload_texture)
    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, im.w, im.h, 0, GL_BGRA, GL_UNSIGNED_BYTE, im.px.data());
    glGenerateMipmap(GL_TEXTURE_2D); glBindTexture(GL_TEXTURE_2D, 0); return t;
}
inline GLuint upload_texture_linear(const Image& im) {   // no mipmaps (label / pin / close button)
    GLuint t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, im.w, im.h, 0, GL_BGRA, GL_UNSIGNED_BYTE, im.px.data());
    glBindTexture(GL_TEXTURE_2D, 0); return t;
}

// ── label texture ────────────────────────────────────────────────────────────
inline Tex make_label_tex(const std::wstring& title) {
    double us = std::max(g_UI_SCALE, 1.0); int pt = (int)(13 * us);
    auto font = makeFont(L"Arial", (float)pt);
    int max_px = (int)(280 * us);
    auto measure = [&](const std::wstring& t) { int l, tp, r, b; inkBBox(t, *font, l, tp, r, b); return r - l; };
    std::wstring text = title;
    while (text.size() > 4 && measure(text) > max_px) text.pop_back();
    if (text.size() < title.size()) { text.pop_back(); text += L"\u2026"; }
    int l, tp, r, b; inkBBox(text, *font, l, tp, r, b);
    int tw = r - l, th = b - tp, top_offset = tp < 0 ? -tp : 0;
    int pad = (int)(6 * us), w = tw + pad * 2, h = th + pad * 2;
    const int SS = 2; int SW = w * SS, SH = h * SS;
    auto font2 = makeFont(L"Arial", (float)((int)(13 * us) * SS));
    Image sw; sw.alloc(SW, SH); sw.fill(15, 15, 18, 255);
    drawTextOrigin(sw, text, *font2, (float)(pad * SS), (float)((pad + top_offset) * SS), Gdiplus::Color(255, 255, 255, 255));
    int mx = 1; std::vector<int> diff((size_t)SW * SH);
    const int bg[3] = {18, 15, 15};  // BGR of (15,15,18)
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        const uint8_t* p = sw.at(x, y);
        int d = std::max({std::abs(p[0] - bg[0]), std::abs(p[1] - bg[1]), std::abs(p[2] - bg[2])});
        diff[(size_t)y * SW + x] = d; mx = std::max(mx, d);
    }
    for (int y = 0; y < SH; y++) for (int x = 0; x < SW; x++) {
        int a = std::clamp((int)(diff[(size_t)y * SW + x] * (255.0 / mx)), 0, 255); sw.at(x, y)[3] = (uint8_t)a;
    }
    Image fin = resizeArea(sw, w, h); flipV(fin);
    Tex t; t.id = upload_texture_linear(fin); t.w = w; t.h = h; return t;
}

// ── pin badge ────────────────────────────────────────────────────────────────
inline Tex make_pin_tex() {
    Image s; s.alloc(22, 22);
    fillCircle(s, 11, 11, 11, 30, 30, 40, 200);
    auto f = makeFont(L"Segoe UI Emoji", 14);
    Image layer; layer.alloc(22, 22);
    Gdiplus::Bitmap bm(22, 22, 22 * 4, PixelFormat32bppARGB, layer.px.data());
    Gdiplus::Graphics g(&bm); g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    auto sfp = typoFormat(); Gdiplus::StringFormat& sf = *sfp; Gdiplus::RectF box;
    g.MeasureString(L"\U0001F4CC", -1, f.get(), Gdiplus::PointF(0, 0), &sf, &box);
    Gdiplus::SolidBrush br(Gdiplus::Color(255, 255, 220, 60));
    g.DrawString(L"\U0001F4CC", -1, f.get(), Gdiplus::PointF((22 - box.Width) / 2, (22 - box.Height) / 2), &sf, &br);
    alphaOver(s, layer, 0, 0); flipV(s);
    Tex t; t.id = upload_texture_linear(s); t.w = 22; t.h = 22; return t;
}

// ── close (trash) button ─────────────────────────────────────────────────────
inline int close_btn_r() { return std::max(28, (int)(38 * g_UI_SCALE)); }
inline Tex make_close_btn_tex(bool hovered) {
    int R = close_btn_r(), size = R * 2, scale = 3, S = size * scale;
    Image big; big.alloc(S, S);
    fillCircle(big, S / 2 + scale, S / 2 + scale, S / 2 - scale, 255, 255, 255, 55);
    fillCircle(big, S / 2, S / 2, S / 2, 255, 255, 255, hovered ? 55 : 30);
    if (hovered) fillCircle(big, S / 2, S / 2, S / 2, 47, 111, 214, 60);
    fillCircle(big, S / 2, S / 2, S / 2 - scale, 255, 255, 255, 50, scale * 2);
    bool loaded = false;
    try {
        fs::path ip = exe_path().parent_path() / L"trash_icon.png"; std::error_code ec;
        Image icon;
        if (fs::exists(ip, ec) && loadImageFile(ip, icon)) {
            for (int y = 0; y < icon.h; y++) for (int x = 0; x < icon.w; x++) { uint8_t* p = icon.at(x, y); p[3] = p[2]; }  // alpha = red
            int isz = (int)(S * 0.55); Image sc = resizeBicubic(icon, isz, isz);
            alphaOver(big, sc, (S - isz) / 2, (S - isz) / 2); loaded = true;
        }
    } catch (...) {}
    if (!loaded) {
        auto f = makeFont(L"Segoe UI Symbol", (float)(int)(S * 0.38), true);
        Image layer; layer.alloc(S, S);
        drawTextCentered(layer, L"\u2715", *f, S / 2.0f, S / 2.0f, Gdiplus::Color(255, 255, 255, 255));
        alphaOver(big, layer, 0, 0);
    }
    Image fin = resizeArea(big, size, size); flipV(fin);
    Tex t; t.id = upload_texture_linear(fin); t.w = size; t.h = size; return t;
}

// ── confirmation popup ───────────────────────────────────────────────────────
inline Tex build_popup_tex(bool cancel_hov, bool confirm_hov) {
    double s = g_UI_SCALE; int pw = (int)(360 * s), ph = (int)(220 * s), RADIUS = (int)(16 * s), sc = 2;
    int SW = pw * sc, SH = ph * sc; Image img; img.alloc(SW, SH);
    fillRR(img, 0, 0, SW - 1, SH - 1, RADIUS * sc, 42, 42, 46, 215);
    outlineRR(img, 0, 0, SW - 1, SH - 1, RADIUS * sc, sc, 255, 255, 255, 55);
    auto fnt = makeFont(L"Segoe UI", (float)((int)(16 * s) * sc));
    auto fbtn = makeFont(L"Segoe UI", (float)((int)(13 * s) * sc));
    const std::wstring lines[3] = {L"Are you sure you want to close", L"all running applications?", L"(Pinned apps will be spared)"};
    int lw[3], lh[3], lt[3], lgap = (int)(6 * sc), total = 0;
    for (int i = 0; i < 3; i++) { int l, t, r, b; inkBBox(lines[i], *fnt, l, t, r, b); lw[i] = r - l; lh[i] = b - t; lt[i] = t; total += lh[i]; }
    total += lgap * 2;
    int y_off = (SH / 2 - (int)(40 * sc)) - total / 2;
    for (int i = 0; i < 3; i++) {
        int lx = (SW - lw[i]) / 2;
        drawTextOrigin(img, lines[i], *fnt, (float)lx, (float)(y_off - lt[i]), Gdiplus::Color(255, 255, 255, 255));
        y_off += lh[i] + lgap;
    }
    int btn_h = (int)(38 * sc), btn_w = (int)(140 * sc), btn_gap = (int)(14 * sc), btn_y = SH / 2 + (int)(28 * sc);
    int cancel_x = SW / 2 - btn_gap / 2 - btn_w, ok_x = SW / 2 + btn_gap / 2, btn_r = (int)(9 * sc);
    auto draw_btn = [&](int x, int y, int w, int h, int fr, int fg, int fb, bool hov, const std::wstring& text) {
        fillRR(img, x, y + sc * 2, x + w, y + h + sc * 2, btn_r, fr, fg, fb, 80);
        fillRR(img, x, y - sc, x + w, y + h - sc, btn_r, 255, 255, 255, 40);
        int boost = hov ? 15 : 0;
        fillRR(img, x, y, x + w, y + h, btn_r, std::min(255, fr + boost), std::min(255, fg + boost), std::min(255, fb + boost), 255);
        outlineRR(img, x, y, x + w, y + h, btn_r, sc, 255, 255, 255, 60);
        int l, t, r, b; inkBBox(text, *fbtn, l, t, r, b); int tw2 = r - l, th2 = b - t;
        drawTextOrigin(img, text, *fbtn, (float)(x + (w - tw2) / 2), (float)(y + (h - th2) / 2 - t), Gdiplus::Color(255, 255, 255, 255));
    };
    draw_btn(cancel_x, btn_y, btn_w, btn_h, 74, 74, 74, cancel_hov, L"Cancel");
    draw_btn(ok_x, btn_y, btn_w, btn_h, 47, 111, 214, confirm_hov, L"Close All");
    Image fin = resizeArea(img, pw, ph); flipV(fin);
    Tex t; t.id = upload_texture(fin); t.w = pw; t.h = ph; return t;
}
