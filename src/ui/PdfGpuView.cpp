#include "PdfGpuView.h"
#include "ViewCursorPolicy.h"
#include <QDynamicPropertyChangeEvent>
#include <QScopeGuard>
#include "SharpRenderRegion.h"
#include "annotations/MarqueeSelect.h"
#include "core/EarlyOpen.h"
#include "core/StartupGlAudit.h"
#include "PageSizeBadge.h"
#include "LoadingBadge.h"
#include "ThemeTokens.h"
#include "../core/PdfiumLock.h"
#include "../core/PdfDocument.h"
#include <QOpenGLExtraFunctions>
#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QWheelEvent>
#include <QPainter>
#include <QOpenGLFramebufferObject>
#include <QPainterPath>
#include <QDebug>
#include <QApplication>
#include <QFontDatabase>
#include <cmath>
#include <QVector4D>
#include <QDateTime>
#include <QElapsedTimer>

// ponytail: max live tiles = 120 (~30 MB at 512×512 RGBA). Prevents unbounded
// accumulation during pan; farthest-from-viewport tiles evicted when exceeded.
static constexpr int kMaxLiveTiles = 120;

// Unit quad: position (x,y) in [-1,1] + texcoord (u,v) in [0,1].
// Row 0 of QImage = top of image → UV(0,0) = top-left of texture.
static const float kQuad[] = {
    -1.f, -1.f,  0.f, 0.f,   // top-left
     1.f, -1.f,  1.f, 0.f,   // top-right
    -1.f,  1.f,  0.f, 1.f,   // bottom-left
     1.f,  1.f,  1.f, 1.f,   // bottom-right
};

static const char* kVert = R"(
#version 330 core
layout(location=0) in vec2 aPos;
layout(location=1) in vec2 aUV;
out vec2 vUV;
uniform mat4 u_transform;
void main() {
    vUV = aUV;
    gl_Position = u_transform * vec4(aPos, 0.0, 1.0);
}
)";

static const char* kFrag = R"(
#version 330 core
in vec2 vUV;
out vec4 fragColor;
uniform sampler2D u_tex;
uniform bool u_hasTex;
uniform vec4 u_bgColor;
void main() {
    if (!u_hasTex) { fragColor = u_bgColor; return; }
    // Page is opaque (white canvas background). Force alpha=1 so the gray
    // viewport clear color (glClearColor 80,80,80) can never bleed through
    // anti-aliased / partial-alpha pixels in the page texture. (bug F: gray veil)
    fragColor = vec4(texture(u_tex, vUV).rgb, 1.0);
}
)";

// ── Ghost baseline & font helpers (§3.5) ────────────────────────────────────
QPointF trGhostBaseline(const QRectF& dispRect) {
    return QPointF(dispRect.left() + 4.0, dispRect.bottom() - 2.0);
}
qreal trGhostPixelSize(float fontSizePt, double zoom) {
    return static_cast<qreal>(fontSizePt) * zoom;
}
static QFont trNoteFont(const QString& fallbackFamily) {
    static bool loaded = false;
    static QString dejaVuFamily;
    if (!loaded) {
        loaded = true;
        int id = QFontDatabase::addApplicationFont(":/fonts/DejaVuSans.ttf");
        if (id >= 0) {
            QStringList families = QFontDatabase::applicationFontFamilies(id);
            if (!families.isEmpty()) dejaVuFamily = families.first();
        }
        if (dejaVuFamily.isEmpty()) {
            qWarning() << "[ghost] DejaVuSans not found, using system font";
        }
    }
    return QFont(dejaVuFamily.isEmpty() ? fallbackFamily : dejaVuFamily);
}

// ── Constructor / Destructor ──────────────────────────────────────────────────

PdfGpuView::PdfGpuView(QWidget* parent)
    : QOpenGLWidget(parent)
    , m_vbo(QOpenGLBuffer::VertexBuffer)
{
    // B3 (SPEC_DC): badge "216 x 279 mm" goc duoi-trai khi re chuot
    m_sizeBadge = new PageSizeBadge(this);
    setMouseTracking(true);
    updateViewCursor({});
    m_zoomTimer = new QTimer(this);
    m_zoomTimer->setSingleShot(true);
    m_zoomTimer->setInterval(150);
    connect(m_zoomTimer, &QTimer::timeout, this, [this]{
        emit zoomChanged(m_zoom);
    });

    m_tileTimer = new QTimer(this);
    m_tileTimer->setSingleShot(true);
    m_tileTimer->setInterval(120);
    connect(m_tileTimer, &QTimer::timeout, this, &PdfGpuView::requestTiles);

    // Flash khung dich khi nhay link noi bo (SPEC_PDF_LINKS muc 4).
    m_flashTimer = new QTimer(this);
    m_flashTimer->setInterval(50);
    connect(m_flashTimer, &QTimer::timeout, this, [this] {
        if (m_flashClock.elapsed() >= 1000) {
            m_flashTimer->stop();
            m_flashRect = QRectF();
        }
        update();
    });

    setFocusPolicy(Qt::StrongFocus);

    // Link tinh xong o background: cap nhat con tro/hover ngay (SPEC_NO_SYNC_PAGELOAD).
    connect(PdfLinks::notifier(), &PdfLinksNotifier::linksReady, this,
            [this](quintptr doc, int page) { onLinksReady(doc, page); });
}

void PdfGpuView::probeReleaseGl() {
    if (!m_program || !context()) return;
    makeCurrent();
    delete m_ssFbo; m_ssFbo = nullptr; m_ssFboSize = QSize();
    if (m_texture) { glDeleteTextures(1, &m_texture); m_texture = 0; }
    QOpenGLContext* cur = QOpenGLContext::currentContext();
    QOpenGLExtraFunctions* glx = cur ? cur->extraFunctions() : nullptr;
    if (glx && m_vecVao) { glx->glDeleteVertexArrays(1, &m_vecVao); m_vecVao = 0; }
    GLuint* bufs[] = { &m_vecVboPos, &m_vecVboCol, &m_vecVboQuad, &m_vecVboWidth, &m_vecVboDepth, &m_vecVboClip,
                       &m_fillVboPos, &m_fillVboCol, &m_fillVboDepth, &m_fillVboClip };
    for (GLuint* b : bufs) if (*b) { glDeleteBuffers(1, b); *b = 0; }
    if (glx && m_fillVao) { glx->glDeleteVertexArrays(1, &m_fillVao); m_fillVao = 0; }
    m_vecUploadedPage = -1;
    if (m_vgrUnifiedInit) { m_vgrUnified.release(); m_vgrUnifiedInit = false; }
    glFinish();
    doneCurrent();
}

PdfGpuView::~PdfGpuView() {
    // Clean up GL resources if context was initialized
    if (m_program) {
        makeCurrent();
        if (m_texture) { glDeleteTextures(1, &m_texture); m_texture = 0; }
        delete m_program; m_program = nullptr;
        m_vao.destroy();
        m_vbo.destroy();
        // Vector overlay cleanup
        if (m_vecProg) { delete m_vecProg; m_vecProg = nullptr; }
        if (m_fillProg) { delete m_fillProg; m_fillProg = nullptr; }
        if (m_tileProg) { delete m_tileProg; m_tileProg = nullptr; }
        QOpenGLContext* cur = QOpenGLContext::currentContext();
        QOpenGLExtraFunctions* glx = cur ? cur->extraFunctions() : nullptr;
        if (glx && m_vecVao) { glx->glDeleteVertexArrays(1, &m_vecVao); m_vecVao = 0; }
        if (m_vecVboPos) { glDeleteBuffers(1, &m_vecVboPos); m_vecVboPos = 0; }
        if (m_vecVboCol) { glDeleteBuffers(1, &m_vecVboCol); m_vecVboCol = 0; }
        if (m_vecVboQuad) { glDeleteBuffers(1, &m_vecVboQuad); m_vecVboQuad = 0; }
        if (m_vecVboWidth) { glDeleteBuffers(1, &m_vecVboWidth); m_vecVboWidth = 0; }
        if (m_vecVboDepth) { glDeleteBuffers(1, &m_vecVboDepth); m_vecVboDepth = 0; }
        if (m_vecVboClip) { glDeleteBuffers(1, &m_vecVboClip); m_vecVboClip = 0; }
        if (glx && m_fillVao) { glx->glDeleteVertexArrays(1, &m_fillVao); m_fillVao = 0; }
        if (m_fillVboPos) { glDeleteBuffers(1, &m_fillVboPos); m_fillVboPos = 0; }
        if (m_fillVboCol) { glDeleteBuffers(1, &m_fillVboCol); m_fillVboCol = 0; }
        if (m_fillVboDepth) { glDeleteBuffers(1, &m_fillVboDepth); m_fillVboDepth = 0; }
        if (m_fillVboClip) { glDeleteBuffers(1, &m_fillVboClip); m_fillVboClip = 0; }
        if (glx && m_tileVao) { glx->glDeleteVertexArrays(1, &m_tileVao); m_tileVao = 0; }
        if (m_tileVbo) { glDeleteBuffers(1, &m_tileVbo); m_tileVbo = 0; }
        delete m_ssFbo; m_ssFbo = nullptr; m_ssFboSize = QSize();
        for (GLuint t : m_tileTexText) if (t) glDeleteTextures(1, &t);
        for (GLuint t : m_tileTexImg) if (t) glDeleteTextures(1, &t);
        m_tileTexText.clear();
        m_tileTexImg.clear();
        doneCurrent();
    }
}

// ── OpenGL lifecycle ──────────────────────────────────────────────────────────

void PdfGpuView::initializeGL() {
    initializeOpenGLFunctions();
    if (trstartup::enabled())
        trstartup::glaudit::context(this, QOpenGLContext::currentContext());
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    m_program = new QOpenGLShaderProgram(this);
    const bool rasterVertex = m_program->addShaderFromSourceCode(QOpenGLShader::Vertex, kVert);
    trstartup::glaudit::programStage(this, "raster", "vertex", rasterVertex, m_program);
    const bool rasterFragment = m_program->addShaderFromSourceCode(QOpenGLShader::Fragment, kFrag);
    trstartup::glaudit::programStage(this, "raster", "fragment", rasterFragment, m_program);
    const bool rasterLink = m_program->link();
    trstartup::glaudit::programStage(this, "raster", "link", rasterLink, m_program);

    const bool rasterBind = m_program->bind();
    trstartup::glaudit::programStage(this, "raster", "bind", rasterBind, m_program);
    m_program->setUniformValue("u_tex", 0);
    m_uTransform = m_program->uniformLocation("u_transform");
    m_uHasTex    = m_program->uniformLocation("u_hasTex");
    m_uBgColor   = m_program->uniformLocation("u_bgColor");
    m_program->release();

    m_vao.create();
    m_vbo.create();
    m_vbo.setUsagePattern(QOpenGLBuffer::StaticDraw);

    // Vector overlay shader
    static const char* vecVsrc = R"(
        #version 330 core
        layout(location = 0) in vec2 aCorner;
        layout(location = 1) in vec2 aP0;
        layout(location = 2) in vec2 aP1;
        layout(location = 3) in vec4 aColor;
        layout(location = 4) in float aWidthPt;
        layout(location = 5) in float aDepth;
        layout(location = 6) in float aClipIdx;
        uniform mat4  uMvp;
        uniform vec2  uViewport;
        uniform float uPxPerPt;
        uniform float uCovFloor;   // san do duc cho net mong hon 1px
        uniform vec4  uClips[64];
        out vec4 vColor;
        flat out vec4 vClip;
        out vec2 vPagePos;
        out float vHalfW;
        out float vDistPx;
        void main() {
            vec4 c0 = uMvp * vec4(aP0, 0.0, 1.0);
            vec4 c1 = uMvp * vec4(aP1, 0.0, 1.0);
            vec2 s0 = (c0.xy / c0.w * 0.5 + 0.5) * uViewport;
            vec2 s1 = (c1.xy / c1.w * 0.5 + 0.5) * uViewport;
            vec2 d  = s1 - s0;
            float L = length(d);
            d = (L > 1e-6) ? d / L : vec2(1.0, 0.0);
            vec2 n  = vec2(-d.y, d.x);
            float wRaw = aWidthPt * uPxPerPt;
            float cov  = 1.0;
            if (aWidthPt > 0.0 && wRaw < 1.0) cov = max(wRaw, uCovFloor);
            float wpx  = max(wRaw, 1.0);
            // Doan ngan hon be rong net (vd. hatch do dai 0, dau tron): keo dai 2 dau de quad khong suy bien
            float ext = max(0.0, wpx - L) * 0.5;
            s0 -= d * ext;
            s1 += d * ext;
            // ponytail: chi noi quad de khu rang cua khi net > 1px; net <= 1px da du xu ly bang cov
            float aaPad = (wRaw > 1.0) ? 1.5 : 0.0;
            float wAA   = wpx + aaPad;
            vec2 p = mix(s0, s1, aCorner.x) + n * (aCorner.y - 0.5) * wAA;
            gl_Position = vec4((p / uViewport) * 2.0 - 1.0, aDepth * 2.0 - 1.0, 1.0);
            vColor = vec4(aColor.rgb, aColor.a * cov);
            vClip = uClips[int(aClipIdx)];
            vPagePos = mix(aP0, aP1, aCorner.x);
            vHalfW  = wpx * 0.5;
            vDistPx = (aCorner.y - 0.5) * wAA;
        }
    )";
    static const char* vecFsrc = R"(
        #version 330 core
        in vec4 vColor;
        flat in vec4 vClip;
        in vec2 vPagePos;
        in float vHalfW;
        in float vDistPx;
        out vec4 fragColor;
        void main() {
            if (vClip.z > 0.0 && (vPagePos.x < vClip.x || vPagePos.x > vClip.x + vClip.z ||
                                  vPagePos.y < vClip.y || vPagePos.y > vClip.y + vClip.w)) discard;
            float d = abs(vDistPx);
            // ponytail: net <= 1px (vHalfW=0.5) giu sac, net > 1px moi lam mem mep
            float aa = (vHalfW <= 0.5) ? 1.0 : clamp(vHalfW + 0.5 - d, 0.0, 1.0);
            if (aa <= 0.0) discard;
            fragColor = vec4(vColor.rgb, vColor.a * aa);
        }
    )";
    m_vecProg = new QOpenGLShaderProgram(this);
    const bool vectorVertex = m_vecProg->addShaderFromSourceCode(QOpenGLShader::Vertex, vecVsrc);
    trstartup::glaudit::programStage(this, "vector", "vertex", vectorVertex, m_vecProg);
    const bool vectorFragment = m_vecProg->addShaderFromSourceCode(QOpenGLShader::Fragment, vecFsrc);
    trstartup::glaudit::programStage(this, "vector", "fragment", vectorFragment, m_vecProg);
    const bool vectorLink = m_vecProg->link();
    trstartup::glaudit::programStage(this, "vector", "link", vectorLink, m_vecProg);
    if (!vectorLink) {
        qDebug() << "[GpuView] vector shader link failed:" << m_vecProg->log();
        delete m_vecProg; m_vecProg = nullptr;
    } else {
        m_vecMvpLoc = m_vecProg->uniformLocation("uMvp");
        m_vecViewportLoc = m_vecProg->uniformLocation("uViewport");
        m_vecPxPerPtLoc = m_vecProg->uniformLocation("uPxPerPt");
        m_vecCovFloorLoc = m_vecProg->uniformLocation("uCovFloor");
    }

    static const char* fillVsrc = R"(
        #version 330 core
        layout(location = 0) in vec2 aPos;
        layout(location = 1) in vec4 aColor;
        layout(location = 2) in float aDepth;
        layout(location = 3) in float aClipIdx;
        uniform mat4 uMvp;
        uniform vec4 uClips[64];
        out vec4 vColor;
        flat out vec4 vClip;
        out vec2 vPagePos;
        void main() {
            vec4 pos = uMvp * vec4(aPos, 0.0, 1.0);
            gl_Position = vec4(pos.xy, (aDepth * 2.0 - 1.0) * pos.w, pos.w);
            vColor = aColor;
            vClip = uClips[int(aClipIdx)];
            vPagePos = aPos;
        }
    )";
    static const char* fillFsrc = R"(
        #version 330 core
        in vec4 vColor;
        flat in vec4 vClip;
        in vec2 vPagePos;
        out vec4 fragColor;
        void main() {
            if (vClip.z > 0.0 && (vPagePos.x < vClip.x || vPagePos.x > vClip.x + vClip.z ||
                                  vPagePos.y < vClip.y || vPagePos.y > vClip.y + vClip.w)) discard;
            fragColor = vColor;
        }
    )";
    m_fillProg = new QOpenGLShaderProgram(this);
    const bool fillVertex = m_fillProg->addShaderFromSourceCode(QOpenGLShader::Vertex, fillVsrc);
    trstartup::glaudit::programStage(this, "fill", "vertex", fillVertex, m_fillProg);
    const bool fillFragment = m_fillProg->addShaderFromSourceCode(QOpenGLShader::Fragment, fillFsrc);
    trstartup::glaudit::programStage(this, "fill", "fragment", fillFragment, m_fillProg);
    const bool fillLink = m_fillProg->link();
    trstartup::glaudit::programStage(this, "fill", "link", fillLink, m_fillProg);
    if (!fillLink) {
        qDebug() << "[GpuView] fill shader link failed:" << m_fillProg->log();
        delete m_fillProg; m_fillProg = nullptr;
    } else {
        m_fillMvpLoc = m_fillProg->uniformLocation("uMvp");
    }

    static const char* tileVsrc = R"(
        #version 330 core
        layout(location = 0) in vec2 aCorner;
        uniform mat4  uMvp;
        uniform vec4  uRect;
        uniform float uDepth;
        uniform vec4  uClips[64];
        uniform float uClipIdx;
        out vec2 vUV;
        flat out vec4 vClip;
        out vec2 vPagePos;
        void main() {
            vec2 p = uRect.xy + aCorner * uRect.zw;
            vec4 pos = uMvp * vec4(p, 0.0, 1.0);
            gl_Position = vec4(pos.xy, (uDepth * 2.0 - 1.0) * pos.w, pos.w);
            vUV = aCorner;
            vClip = uClips[int(uClipIdx)];
            vPagePos = p;
        }
    )";
    static const char* tileFsrc = R"(
        #version 330 core
        uniform sampler2D uTex;
        uniform int  uIsAlpha;
        uniform vec4 uColor;
        in vec2 vUV;
        flat in vec4 vClip;
        in vec2 vPagePos;
        out vec4 fragColor;
        void main() {
            if (vClip.z > 0.0 && (vPagePos.x < vClip.x || vPagePos.x > vClip.x + vClip.z ||
                                  vPagePos.y < vClip.y || vPagePos.y > vClip.y + vClip.w)) discard;
            vec4 c;
            if (uIsAlpha == 1) c = vec4(uColor.rgb, texture(uTex, vUV).r);
            else               c = texture(uTex, vUV);
            if (c.a < 0.02) discard;
            fragColor = c;
        }
    )";
    m_tileProg = new QOpenGLShaderProgram(this);
    const bool tileVertex = m_tileProg->addShaderFromSourceCode(QOpenGLShader::Vertex, tileVsrc);
    trstartup::glaudit::programStage(this, "tile", "vertex", tileVertex, m_tileProg);
    const bool tileFragment = m_tileProg->addShaderFromSourceCode(QOpenGLShader::Fragment, tileFsrc);
    trstartup::glaudit::programStage(this, "tile", "fragment", tileFragment, m_tileProg);
    const bool tileLink = m_tileProg->link();
    trstartup::glaudit::programStage(this, "tile", "link", tileLink, m_tileProg);
    if (!tileLink) {
        qDebug() << "[GpuView] tile shader link failed:" << m_tileProg->log();
        delete m_tileProg; m_tileProg = nullptr;
    } else {
        m_tileMvpLoc = m_tileProg->uniformLocation("uMvp");
        m_tileRectLoc = m_tileProg->uniformLocation("uRect");
        m_tileDepthLoc = m_tileProg->uniformLocation("uDepth");
        m_tileTexLoc = m_tileProg->uniformLocation("uTex");
        m_tileIsAlphaLoc = m_tileProg->uniformLocation("uIsAlpha");
        m_tileColorLoc = m_tileProg->uniformLocation("uColor");
        m_tileClipIdxLoc = m_tileProg->uniformLocation("uClipIdx");
    }

    {
        QOpenGLVertexArrayObject::Binder binder(&m_vao);
        m_vbo.bind();
        m_vbo.allocate(kQuad, sizeof(kQuad));
        // position: attrib 0, 2 floats, stride=4 floats, offset=0
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
        // texcoord: attrib 1, 2 floats, stride=4 floats, offset=2 floats
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                              reinterpret_cast<void*>(2 * sizeof(float)));
        m_vbo.release();
    }

    static const float tileQuad[] = { 0,0, 0,1, 1,0, 1,1 };
    QOpenGLContext* curCtx = QOpenGLContext::currentContext();
    QOpenGLExtraFunctions* glx = curCtx ? curCtx->extraFunctions() : nullptr;
    if (!glx) return;
    glx->glGenVertexArrays(1, &m_tileVao);
    glx->glBindVertexArray(m_tileVao);
    GLuint tileVbo = 0;
    glGenBuffers(1, &tileVbo);
    m_tileVbo = tileVbo;
    glBindBuffer(GL_ARRAY_BUFFER, tileVbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(tileQuad), tileQuad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
    glx->glBindVertexArray(0);

    {
        GLint _maxTex = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &_maxTex);
        const GLubyte* _r = glGetString(GL_RENDERER);
        const GLubyte* _v = glGetString(GL_VERSION);
        qDebug().noquote() << "[glinfo] MAX_TEXTURE_SIZE=" << _maxTex
                           << "renderer=" << (_r ? reinterpret_cast<const char*>(_r) : "?")
                           << "version=" << (_v ? reinterpret_cast<const char*>(_v) : "?");
    }
}

void PdfGpuView::resizeGL(int, int) {
    update();
}

// ── Texture upload ────────────────────────────────────────────────────────────

void PdfGpuView::uploadTexture(const QImage& img) {
    QElapsedTimer _tt; _tt.start();
    if (!m_texture) glGenTextures(1, &m_texture);
    glBindTexture(GL_TEXTURE_2D, m_texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    int w = img.width(), h = img.height();
    GLint rowLen = img.bytesPerLine() / 4;
    if (rowLen != w)
        glPixelStorei(GL_UNPACK_ROW_LENGTH, rowLen);

    if (w == m_texW && h == m_texH) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, img.constBits());
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, img.constBits());
        g_gpuTexBytes.fetchAndAddOrdered(qint64(w) * h * 4); g_gpuTexAlive.fetchAndAddOrdered(1);
        m_texW = w;
        m_texH = h;
    }

    if (rowLen != w)
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

    qDebug().noquote() << QString("[perf] texUpload ms=%1 w=%2 h=%3")
                              .arg(_tt.elapsed(), 3).arg(w).arg(h);
}

// ── Transform ─────────────────────────────────────────────────────────────────

QPointF PdfGpuView::pageOrigin() const {
    double pw = m_pageSizePt.width()  * m_zoom;
    double ph = m_pageSizePt.height() * m_zoom;
    return QPointF(width()  / 2.0 - pw / 2.0,
                   height() / 2.0 - ph / 2.0) + m_panOffset;
}

QMatrix4x4 PdfGpuView::computeTransform() const {
    double pw = m_pageSizePt.width()  * m_zoom;
    double ph = m_pageSizePt.height() * m_zoom;
    QPointF orig = pageOrigin();

    // Orthographic: pixel space, y-down (0,0 = top-left, width,height = bottom-right)
    // ortho(left, right, bottom, top, near, far)
    QMatrix4x4 m;
    m.ortho(0.f, (float)width(), (float)height(), 0.f, -1.f, 1.f);
    // Place unit quad at page rect center in pixel space
    m.translate((float)(orig.x() + pw * 0.5), (float)(orig.y() + ph * 0.5), 0.f);
    m.scale((float)(pw * 0.5), (float)(ph * 0.5), 1.f);
    return m;
}

QMatrix4x4 PdfGpuView::vectorTransform() const {
    return vectorTransform(width(), height(), m_zoom, pageOrigin());
}

QMatrix4x4 PdfGpuView::vectorTransform(int vpW, int vpH, double zoom, QPointF orig) const {
    // Dinh vector o DON VI DIEM PDF CHUA XOAY, Y-down. Doi sang pixel viewport, co ap /Rotate.
    const QSizeF vp = m_vecLayer ? m_vecLayer->pageSizePt() : QSizeF();
    if (vp.width() <= 0 || vp.height() <= 0) return QMatrix4x4();

    const double pw   = m_pageSizePt.width()  * zoom;   // be ngang trang tren viewport, px (DA xoay)
    const double ph   = m_pageSizePt.height() * zoom;
    const int rot = m_vecLayer->rotation() & 3;

    // Voi rot le, be ngang tren man ung voi CHIEU CAO hop chua xoay va nguoc lai.
    const double sx = (rot & 1) ? (pw / vp.height()) : (pw / vp.width());
    const double sy = (rot & 1) ? (ph / vp.width())  : (ph / vp.height());

    QMatrix4x4 m;
    m.ortho(0.f, (float)vpW, (float)vpH, 0.f, -1.f, 1.f);
    m.translate((float)orig.x(), (float)orig.y(), 0.f);
    switch (rot) {
        case 1: m.translate((float)pw, 0.f, 0.f);        m.rotate(90.f,  0.f, 0.f, 1.f); break;
        case 2: m.translate((float)pw, (float)ph, 0.f);  m.rotate(180.f, 0.f, 0.f, 1.f); break;
        case 3: m.translate(0.f, (float)ph, 0.f);        m.rotate(270.f, 0.f, 0.f, 1.f); break;
        default: break;
    }
    m.scale((float)sx, (float)sy, 1.f);
    return m;
}

// ── Paint ─────────────────────────────────────────────────────────────────────

void PdfGpuView::paintGL() {
    ++m_paintSerial;   // selftest markup-lat: moc paint thuc
    // shouldUseVectorOverlay() da bao gom: layer san sang + dung trang + du noi dung (isComplete).
    // Chi co HAI trang thai: lop vector BAT (raster bi bo hoan toan) hoac TAT (chi co raster).
    const bool pureVector = shouldUseVectorOverlay();
    QElapsedTimer _pgT; _pgT.start();
    qint64 _msBase = 0, _msVec = 0, _msFgn = 0;

    drawPageBase(pureVector);
    _msBase = _pgT.elapsed();

    // Overlays via QPainter (drawn on top of GL — valid inside paintGL for QOpenGLWidget)
    {
        bool _needQP = (!m_hasImage && !m_loading) ||
            m_selecting || m_drawingShape ||
            (m_sigPickMode && m_sigActive) ||
            (m_loading && !m_hasImage) ||
            (m_hasImage && !m_pageSizePt.isEmpty()) ||
            (pureVector && !m_pageSizePt.isEmpty());     // lop vector du de ve, khong can raster
        if (!_needQP) return;
    }

    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);

    // W2 (01/09): man hinh CHAO chi duoc hoi "co tai lieu mo khong" (hasDocument),
    // khong duoc hoi "co anh raster khong" (m_hasImage). Trang quai ve bang lop
    // vector ma raster bi choi (heavycap) tung bi phu chu "Open a PDF" len ban ve.
    // Da mo tai lieu ma chua co gi de ve => nen trong (loading thi da co nhanh duoi).
    if (!hasDocument() && m_loading && !m_hasImage && !m_loadPreview.isNull()) {
        // 1.6: dang mo tep ma da co anh xem truoc (cache dia / thumbnail he thong) ⇒ ve no thay man chao.
        const QSizeF fit = QSizeF(m_loadPreview.size()).scaled(QSizeF(width() - 48.0, height() - 48.0), Qt::KeepAspectRatio);
        const QRectF pr((width() - fit.width()) / 2.0, (height() - fit.height()) / 2.0, fit.width(), fit.height());
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(rect(), deskBgColor());
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        p.fillRect(pr, Qt::white);  // bb-ok: mau du lieu/overlay/test
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(pr, m_loadPreview);
        { static bool once = false; if (!once) { once = true; qDebug().noquote() << "[preview] VE LAN DAU (PdfGpuView, doc chua mo) t_ms=" << EarlyOpen::sinceProcessStartMs(); } }
        return;
    }
    if (!hasDocument()) {
        // W3 (01/09): xoa nen bang Source truoc khi ve chu — QOpenGLWidget khong
        // tu xoa lop QPainter giua cac khung hinh, chu cu chong thanh nho kep (§2.4).
        p.setCompositionMode(QPainter::CompositionMode_Source);
        p.fillRect(rect(), deskBgColor());
        p.setCompositionMode(QPainter::CompositionMode_SourceOver);
        // LUOT 42 (30/09): chu man chao ve qua QImage CPU, khong qua glyph cache
        // GL — cung goc benh voi chu Loading (xem LoadingBadge.h). Man chao nay
        // (!hasDocument()) van con ve truc tiep tren QOpenGLWidget nay, khac voi
        // ContinuousView (da doi han sang tab "Welcome" rieng tu LUOT 35).
        {
            const QImage badge = loadingBadgeImage(
                QStringLiteral("TorReader PDF\n\nOpen a PDF to get started\n"
                                "File → Open   or   drag & drop"),
                13, false, QColor(200, 200, 200), devicePixelRatioF());  // bb-ok: mau du lieu/overlay/test
            drawLoadingBadge(p, rect(), badge);
        }
        return;
    }

    if ((m_hasImage || pureVector) && !m_pageSizePt.isEmpty()) {
        double pw = m_pageSizePt.width()  * m_zoom;
        double ph = m_pageSizePt.height() * m_zoom;
        QPointF orig = pageOrigin();
        const double sh = 4.0;
        if (pureVector) {
            p.fillRect(QRectF(orig.x(), orig.y(), pw, ph), Qt::white);  // bb-ok: mau du lieu/overlay/test
        }
        // DB-01: bong mem nhieu lop (truoc: 2 vach den cung 4px)
        Q_UNUSED(sh);
        {
            // chi to bong NGOAI trang (khong phu len noi dung trang)
            QPainterPath outside; outside.addRect(QRectF(rect()));
            QPainterPath pg; pg.addRect(QRectF(orig.x(), orig.y(), pw, ph));
            p.save();
            p.setClipPath(outside.subtracted(pg));
            for (int li = 1; li <= 8; ++li)
                p.fillRect(QRectF(orig.x() - li + 1, orig.y() - li + 5, pw + 2 * li - 2, ph + 2 * li - 2),
                           m_darkMode ? QColor(0, 0, 0, 34) : QColor(15, 30, 60, 12));  // bb-ok: mau du lieu/overlay/test
            p.setPen(m_darkMode ? QColor(255, 255, 255, 46) : QColor(15, 30, 60, 28));  // bb-ok: mau du lieu/overlay/test
            p.setBrush(Qt::NoBrush);
            p.drawRect(QRectF(orig.x() - 0.5, orig.y() - 0.5, pw + 1, ph + 1));
            p.restore();
        }

        drawSharpRegion(p, orig, pureVector);

        // -- Lop vector: THAY THE anh raster (khong phai ve de len). Khi lop nay bat,
        //    khoi ve raster o tren da bi bo qua hoan toan. --
        if (m_vecLayer && m_vecLayer->isReady() && m_vecLayer->pageIndex() == m_pageIndex
            && shouldUseVectorOverlay()) {
            // 🔴 Qt 6.2/Linux: MOI net QPainter sau beginNativePainting() deu BI MAT
            //    (markup, highlight, lop annot -> "select duoc ma khong thay gi").
            //    Cach chac an: DONG han dot QPainter, chay GL tho, roi MO LAI dot moi.
            p.end();
            const qint64 _v0 = _pgT.elapsed();
            drawVectorOverlay();
            _msVec = _pgT.elapsed() - _v0;
            p.begin(this);
            p.setRenderHint(QPainter::Antialiasing);
            { static bool _once=false; if(!_once){ _once=true;
                qDebug().noquote() << "[paintpath] QPainter mo lai sau drawVectorOverlay OK"; } }
        }

        // DB-01: che do Toi -> "giay toi" (ha ~11% do chay, giong ContinuousView), khong chay mat
        if (m_darkMode)
            p.fillRect(QRectF(orig.x(), orig.y(), pw, ph), QColor(0, 0, 0, 12));  // bb-ok: mau du lieu/overlay/test

        const qint64 _f0 = _pgT.elapsed();
        drawForeignAnnotLayers(p, orig, pw, ph, pureVector);
        _msFgn = _pgT.elapsed() - _f0;

        // Highlights (display coords: Y-down, rotation applied)
        if (!m_highlights.isEmpty()) {
            p.save();
            double pageH = m_pageSizePt.height();
            for (int hi = 0; hi < m_highlights.size(); ++hi) {
                QRectF nr = m_highlights[hi].normalized();
                if (nr.width() < 0.5 || nr.height() < 0.5) continue;
                double wx = orig.x() + nr.x()      * m_zoom;
                double wy = orig.y() + nr.y()      * m_zoom;
                if (hi == m_currentHighlightIdx) {
                    // Vong 18 (Z4): mo trong suot kieu Adobe, dong bo voi ContinuousView.
                    p.setBrush(QColor(255, 140, 0, 110));  // bb-ok: mau du lieu/overlay/test
                    p.setPen(QPen(QColor(200, 80, 0, 170), 1.5));  // bb-ok: mau du lieu/overlay/test
                } else {
                    p.setBrush(QColor(255, 220, 0, 90));  // bb-ok: mau du lieu/overlay/test
                    p.setPen(QPen(QColor(255, 150, 0, 160), 1.0));  // bb-ok: mau du lieu/overlay/test
                }
                p.drawRect(QRectF(wx, wy, nr.width() * m_zoom, nr.height() * m_zoom));
            }
            p.restore();
        }

        // Vung chon chu (SPEC_TEXTSEL_ADOBE): cung duong quy doi hien thi nhu
        // highlight, mau xanh ban trong suot kieu Adobe, khong vien.
        if (!m_selRects.isEmpty()) {
            p.save();
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(0, 102, 204, 89));   // rgba(0,102,204,0.35) bb-ok
            for (const QRectF& nr0 : m_selRects) {
                QRectF nr = nr0.normalized();
                if (nr.width() < 0.5 || nr.height() < 0.5) continue;
                p.drawRect(QRectF(orig.x() + nr.x() * m_zoom, orig.y() + nr.y() * m_zoom,
                                  nr.width() * m_zoom, nr.height() * m_zoom));
            }
            p.restore();
        }

        // Flash khung dich khi nhay link noi bo (SPEC_PDF_LINKS muc 4):
        // ve vien ~1 giay roi mo dan. rectDisp cung khong gian toa do hien thi.
        if (!m_flashRect.isEmpty() && m_flashClock.isValid()) {
            double fade = qBound(0.0, 1.0 - m_flashClock.elapsed() / 1000.0, 1.0);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(255, 120, 0, int(255 * fade)), qMax(1.5, 2.0 * m_zoom)));  // bb-ok: mau du lieu/overlay/test
            QRectF wr(orig.x() + m_flashRect.x()      * m_zoom,
                      orig.y() + m_flashRect.y()      * m_zoom,
                      m_flashRect.width()  * m_zoom,
                      m_flashRect.height() * m_zoom);
            p.drawRect(wr);
        }

        // Selection rectangle
        if (m_hasSel) {
            QPointF a = pdfToWidget(m_selRect.topLeft());
            QPointF b = pdfToWidget(m_selRect.bottomRight());
            QRectF wr = QRectF(a, b).normalized().adjusted(-3, -3, 3, 3);
            p.setRenderHint(QPainter::Antialiasing, false);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(0, 120, 215), 1.5, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
            p.drawRect(wr);
            // Insert Image: 4 tay nam goc khi Stamp dang chon (co gian duoc).
            if (m_selResizable) {
                p.setBrush(QColor(0, 120, 215));  // bb-ok: mau du lieu/overlay/test
                p.setPen(Qt::NoPen);
                for (int c = 0; c < 4; ++c) {
                    QPointF hp = pdfToWidget(selHandlePos(c));
                    p.drawRect(QRectF(hp.x() - 5, hp.y() - 5, 10, 10));
                }
            }
        }



        // Chon khung: khung tung markup trong nhom + khung dang keo (net dut xanh).
        for (const QRectF& gr : m_groupRects) {
            QRectF wr = QRectF(pdfToWidget(gr.topLeft()), pdfToWidget(gr.bottomRight())).normalized().adjusted(-3, -3, 3, 3);
            if (m_draggingAnnot) wr.translate(m_dragPixelDelta);
            p.setRenderHint(QPainter::Antialiasing, false);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(0, 120, 215), 1.5, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
            p.drawRect(wr);
        }
        if (m_marquee) {
            const QRectF mr = QRectF(m_marqStart, m_marqEnd).normalized();
            p.setRenderHint(QPainter::Antialiasing, false);
            p.setBrush(QColor(0, 120, 215, 40));  // bb-ok: mau du lieu/overlay/test
            p.setPen(QPen(QColor(0, 120, 215), 1.5, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
            p.drawRect(mr);
        }

        // ── Pending markup overlay (instant feedback until the page re-render bakes it in) ──
        if (!m_pendingMarkups.isEmpty()) {
            p.save();
            p.setRenderHint(QPainter::Antialiasing, true);
            for (const PendingMarkup& pm : m_pendingMarkups) {
                QPointF A = pdfToWidget(pm.a);
                QPointF B = pdfToWidget(pm.b);
                QPen pen(pm.color, qMax(1.0, pm.width * m_zoom));
                p.setPen(pen);
                p.setBrush(pm.fill.alpha() > 0 ? QBrush(pm.fill) : Qt::NoBrush);
                QRectF r = QRectF(A, B).normalized();
                switch (pm.tool) {
                    case AnnotTool::Line:
                        p.drawLine(A, B); break;
                    case AnnotTool::Arrow: {
                        p.drawLine(A, B);
                        double ang = std::atan2(B.y() - A.y(), B.x() - A.x());
                        const double hl = 14.0, d = 0.45;
                        QPointF w1(B.x() - hl * std::cos(ang - d), B.y() - hl * std::sin(ang - d));
                        QPointF w2(B.x() - hl * std::cos(ang + d), B.y() - hl * std::sin(ang + d));
                        p.drawLine(B, w1); p.drawLine(B, w2);
                        break; }
                    case AnnotTool::Rectangle:
                        p.drawRect(r); break;
                    case AnnotTool::Cloud: {
                        QPainterPath path;
                        const double rad = 8.0;
                        auto edge = [&](QPointF p0, QPointF p1, QPointF nrm){
                            double dx=p1.x()-p0.x(), dy=p1.y()-p0.y();
                            double len=std::hypot(dx,dy);
                            if(len<1.0) return;
                            int bumps=qMax(1,int(len/(2.0*rad)));
                            double ux=dx/len, uy=dy/len, seg=len/bumps;
                            for(int i=0;i<bumps;i++){
                                double sx=p0.x()+ux*seg*i, sy=p0.y()+uy*seg*i;
                                for(int k=0;k<=6;k++){
                                    double t=k/6.0;
                                    double px=sx+ux*seg*t, py=sy+uy*seg*t;
                                    double bulge=std::sin(t*3.14159265)*rad;
                                    QPointF q(px+nrm.x()*bulge, py+nrm.y()*bulge);
                                    if(path.isEmpty()) path.moveTo(q); else path.lineTo(q);
                                }
                            }
                        };
                        edge(r.bottomLeft(),  r.bottomRight(), QPointF(0, 1));
                        edge(r.bottomRight(), r.topRight(),    QPointF(1, 0));
                        edge(r.topRight(),    r.topLeft(),     QPointF(0,-1));
                        edge(r.topLeft(),     r.bottomLeft(),  QPointF(-1,0));
                        path.closeSubpath();
                        p.setBrush(Qt::NoBrush);
                        p.drawPath(path);
                        break; }
                    case AnnotTool::Ellipse:
                        p.drawEllipse(r); break;
                    case AnnotTool::Highlight:
                        p.fillRect(r, QColor(255, 255, 0, 110)); break;  // bb-ok: mau du lieu/overlay/test
                    case AnnotTool::Freehand: {
                        if (pm.freehand.size() >= 2) {
                            QPolygonF poly;
                            for (const QPointF& pt : pm.freehand) poly << pdfToWidget(pt);
                            p.setBrush(Qt::NoBrush);
                            p.drawPolyline(poly);
                        }
                        break; }
                    default: break;
                }
            }
            p.restore();
        }

        drawMarkupOverlay(p, orig, pureVector);

    }

    // Text selection overlay (Alt+drag)
    if (m_selecting) {
        QRectF sel = QRectF(m_selStart, m_selEnd).normalized();
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(sel, QColor(0, 120, 255, 50));  // bb-ok: mau du lieu/overlay/test
        p.setPen(QPen(QColor(0, 100, 220, 200), 1));  // bb-ok: mau du lieu/overlay/test
        p.drawRect(sel);
    }

    // Shape preview while dragging
    if (m_drawingShape) {
        p.save();
        QPen dashPen(Qt::blue, 2, Qt::DashLine);  // bb-ok: mau du lieu/overlay/test
        p.setPen(dashPen);
        p.setBrush(Qt::NoBrush);
        QRectF sr(m_shapeStart, m_shapeEnd);
        if (m_tool == ViewTool::Line || m_tool == ViewTool::Arrow) {
            p.drawLine(m_shapeStart, m_shapeEnd);
        } else if (m_tool == ViewTool::Rectangle || m_tool == ViewTool::FreeText || m_tool == ViewTool::Cloud || m_tool == ViewTool::Highlight) {
            p.drawRect(sr.normalized());
        } else if (m_tool == ViewTool::Ellipse) {
            p.drawEllipse(sr.normalized());
        }
        p.restore();
    }

    // Freehand preview while drawing
    if (m_drawingFreehand && m_freehandPoints.size() >= 2) {
        p.save();
        p.setPen(QPen(Qt::blue, 2, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
        QPointF orig = pageOrigin();
        for (int i = 1; i < m_freehandPoints.size(); ++i) {
            QPointF a = m_freehandPoints[i-1] * m_zoom + orig;
            QPointF b = m_freehandPoints[i]   * m_zoom + orig;
            p.drawLine(a, b);
        }
        p.restore();
    }

    // Signature rubber-band
    if (m_sigPickMode && m_sigActive) {
        p.setPen(QPen(QColor(0, 90, 200), 1, Qt::DashLine));  // bb-ok: mau du lieu/overlay/test
        p.setBrush(QColor(0, 90, 200, 40));  // bb-ok: mau du lieu/overlay/test
        p.drawRect(QRectF(m_sigStart, m_sigEnd));
        p.setBrush(Qt::NoBrush);
    }

    // Show loading indicator on ANY state: even when a partial image exists,
    // keep the "Loading…" overlay so the user knows rendering is in progress.
    // 🔴 KHONG duoc chan anh mo tam theo pureVector. Luc LAT TRANG thi hasImage=false
    //    ma pureVector van true => nhanh raster bi bo, neu bo not anh mo tam thi
    //    man hinh TRANG TRON (do that 2026-08-09: 4 khung 0,0% muc).
    //    Luat §2.1: moi thao tac phai hien ra thu gi do NGAY, du mo.
    // Co lop vector DAY DU cho dung trang nay thi da co noi dung that de ve — ve de
    // "trang trang dang tai" len se che mat no (loi man hinh trang, do 2026-08-19).
    // Van giu nguyen lop phu nay cho moi truong hop khac: luat §2.1 "phai hien ra thu
    // gi do NGAY" duoc dam bao boi chinh lop vector.
    if (m_loading && !pureVector) {
        if (!m_hasImage) {
            const QImage& ph = !m_placeholder.isNull() ? m_placeholder : m_loadPreview;
            if (!ph.isNull() && !m_pageSizePt.isEmpty()) {
                // Draw thumbnail placeholder scaled to page rect
                double pw = m_pageSizePt.width() * m_zoom;
                double ph2 = m_pageSizePt.height() * m_zoom;
                QPointF orig = pageOrigin();
                QRectF pageRect(orig.x(), orig.y(), pw, ph2);
                p.fillRect(pageRect, Qt::white);  // bb-ok: mau du lieu/overlay/test
                p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                p.drawImage(pageRect, ph);
                { static bool once = false; if (!once && !m_loadPreview.isNull()) { once = true; qDebug().noquote() << "[preview] VE LAN DAU (PdfGpuView, doc da mo) t_ms=" << EarlyOpen::sinceProcessStartMs(); } }
            } else if (!ph.isNull()) {
                // 1.6: tai lieu chua mo xong (chua biet kich thuoc trang) nhung da co anh cache ⇒ ve vua khung, giua.
                const QSizeF fit = QSizeF(ph.size()).scaled(QSizeF(width() - 48.0, height() - 48.0), Qt::KeepAspectRatio);
                const QRectF pr((width() - fit.width()) / 2.0, (height() - fit.height()) / 2.0, fit.width(), fit.height());
                p.fillRect(rect(), deskBgColor());
                p.fillRect(pr, Qt::white);  // bb-ok: mau du lieu/overlay/test
                p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                p.drawImage(pr, ph);
                { static bool once = false; if (!once && !m_loadPreview.isNull()) { once = true; qDebug().noquote() << "[preview] VE LAN DAU (PdfGpuView, fit) t_ms=" << EarlyOpen::sinceProcessStartMs(); } }
            } else if (!m_pageSizePt.isEmpty()) {
                // No thumbnail — draw blank page rect
                double pw = m_pageSizePt.width() * m_zoom;
                double ph2 = m_pageSizePt.height() * m_zoom;
                QPointF orig = pageOrigin();
                p.fillRect(QRectF(orig.x(), orig.y(), pw, ph2), Qt::white);  // bb-ok: mau du lieu/overlay/test
            } else if (m_pageSizePt.isEmpty()) {
                p.fillRect(rect(), QColor(0, 0, 0, 80));  // bb-ok: mau du lieu/overlay/test
            }
        }
        // "Loading…" chi hien o che do raster; pure vector khong can chu nay
        // 🔴 0928 LƯỢT 13 — va CHI khi trang con TRONG. `m_hasImage` = true ngay
        // tu lan partial dau tien (setPartialImage, :981), tuc la trang DA CO
        // noi dung dang ve dan. Ban truoc ve chu nay de len chinh noi dung do
        // ("chu Loading de len trang") — dung thuoc trong yeu cau 5.
        if (!pureVector && !m_hasImage && m_loadPreview.isNull()) {
            // LUOT 42 (30/09): chu Loading ve qua QImage CPU, khong qua glyph
            // cache GL (widget nay CHINH NO la QOpenGLWidget, xem LoadingBadge.h).
            const QImage badge = loadingBadgeImage(QStringLiteral("Loading…"), 26, true,
                                                    QColor(255, 255, 255), devicePixelRatioF());  // bb-ok: mau du lieu/overlay/test
            drawLoadingBadge(p, rect(), badge);
        }
    }

    // DO: chup khung hinh da dung xong ra PNG (chi khi dat TORREADER_FBDUMP=<thu muc>)
    {
        static const QByteArray _fbDir = qgetenv("TORREADER_FBDUMP");
        if (!_fbDir.isEmpty()) {
            static qint64 _lastDump = 0;
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            static const int _dumpMs = qEnvironmentVariableIntValue("TORREADER_FBDUMP_MS") > 0
                                     ? qEnvironmentVariableIntValue("TORREADER_FBDUMP_MS") : 3000;
            if (now - _lastDump > _dumpMs) {
                _lastDump = now;
                QImage fb = grabFramebuffer();
                if (!fb.isNull()) {
                    const QString fn = QString::fromUtf8(_fbDir) + "/fb_p"
                                     + QString::number(m_pageIndex) + "_"
                                     + QString::number(now) + ".png";
                    fb.save(fn);
                    qDebug().noquote() << "[fbdump] luu" << fn
                                       << fb.width() << "x" << fb.height()
                                       << "pureVector=" << pureVector
                                       << "hasImage=" << m_hasImage
                                       << "tex=" << (m_texture != 0)
                                       << "vecReady=" << (m_vecLayer && m_vecLayer->isReady())
                                       << "vecComplete=" << (m_vecLayer && m_vecLayer->isComplete())
                                       << "vecPage=" << (m_vecLayer ? m_vecLayer->pageIndex() : -1)
                                       << "viewPage=" << m_pageIndex
                                       << "zoom=" << m_zoom;
                }
            }
        }
    }

    if (_pgT.elapsed() >= 60)   // 1027 (6.3): tach khung dung hinh thanh cac pha de biet pha nao dai
        qDebug().noquote() << "[paintms] total=" << _pgT.elapsed() << "base=" << _msBase << "vector=" << _msVec
                           << "fgn=" << _msFgn << "page=" << m_pageIndex;
}

// ── Page management ───────────────────────────────────────────────────────────

void PdfGpuView::setPage(int pageIndex, const QImage& pageImage, QSizeF pageSizePt) {
    // 🔴 Anh raster DAY DU cua trang da ve toi ⇒ no CO chu thich moi ⇒ cho phep dung lai nen
    // vector tu day (xem MainWindow: tao chu thich thi cam tam thoi).
    if (!pageImage.isNull() && !m_vecAnnotSafe.value(pageIndex, true)) {
        m_vecAnnotSafe[pageIndex] = true;
        qDebug().noquote() << "[vector] trang" << pageIndex
                           << "mo lai nen vector (da co anh raster day du)";
    }
    bool pageChanged = (pageIndex != m_pageIndex);
    bool newPage = pageChanged || !m_hasImage;
    int oldPage = m_pageIndex;
    // Low-res guard: only skip when the incoming image is from the SAME page
    // as the last cached image, AND is significantly smaller (= blurry).
    // The tolerance (0.9) prevents 1px rounding differences (e.g. 3999 vs 4000)
    // from triggering the guard — that was the original bug: setPendingPage
    // had already set m_pageIndex to the new page, making newPage=false even
    // for a cross-page jump, and 3999 < 4000 caused a silent discard.
    bool samePage = (pageIndex == m_lastImagePage);
    if (samePage && m_hasImage && !pageImage.isNull() &&
        !m_lastImage.isNull() && pageImage.width() < m_lastImage.width() * 0.9) {
        qDebug() << "[GpuView] setPage SKIP lowres page=" << pageIndex
                 << "newW=" << pageImage.width() << "lastW=" << m_lastImage.width()
                 << "lastPage=" << m_lastImagePage;
        return;
    }
    // Skip if image content is identical (same cacheKey/serial) — avoids
    // redundant texUpload from cache-hit pageReady after setPage already ran.
    if (samePage && !pageImage.isNull() && !m_lastImage.isNull() &&
        pageImage.cacheKey() == m_lastImage.cacheKey() &&
        pageImage.size() == m_lastImage.size()) {
        qDebug().noquote() << "[GpuView] setPage skip duplicate cacheKey page=" << pageIndex
                 << "key=" << pageImage.cacheKey()
                 << "lastKey=" << m_lastImage.cacheKey()
                 << "size=" << pageImage.size();
        return;
    }
    // Auto-fix empty pageSizePt from image dimensions (progressive partial
    // may arrive before PdfDocument has the size).
    if (pageSizePt.isEmpty() && !pageImage.isNull()) {
        pageSizePt = QSizeF(pageImage.width(), pageImage.height());
        qDebug() << "[GpuView] auto-fix pageSizePt from image page=" << pageIndex;
    }
    qDebug() << "[GpuView] setPage idx=" << pageIndex
             << "pageChanged=" << pageChanged
             << "imgSize=" << pageImage.size()
             << "pageSizePt=" << pageSizePt
             << "loading=" << m_loading;
    { static const bool dump = qEnvironmentVariableIsSet("TORREADER_DUMP");
      if (dump && !pageImage.isNull()) {
          QString fn = QString("gpuview_dump_p%1.png").arg(pageIndex);
          pageImage.save(fn);
          qDebug() << "[dump] saved" << fn << "w=" << pageImage.width() << "h=" << pageImage.height();
      }
    }
    m_pageIndex  = pageIndex;
    m_pageSizePt = pageSizePt;
    // LÁT B 09/02: doi trang => giai lai lop vector tu KHO CHUNG theo trang moi. Continuous
    // co the da nap san trang nay (cache .torvec) => Single ve duoc ngay, khong phai cho
    // MainWindow goi lai. paintGL tu doi chieu m_vecUploadedPage voi pageIndex nen an toan.
    m_vecLayer = m_vecSrc ? m_vecSrc->value(m_pageIndex) : nullptr;
    m_loading    = false;
    m_hasImage   = !pageImage.isNull();
    m_placeholder = {};  // clear placeholder now that we have the real image
    if (m_hasImage) m_loadPreview = {};
    if (!pageImage.isNull()) {
        m_lastImage = pageImage;
        m_lastImagePage = pageIndex;
        // Full-resolution render — no cap, no tile dependency
        m_pendingImage = pageImage;
        m_textureDirty = true;
    }
    if (pageChanged) {
        m_highlights.clear();
        m_currentHighlightIdx = -1;
        qDebug().noquote() << "[find] highlights cleared (page change" << oldPage << "→" << pageIndex << ")";
    }
    if (newPage) {
        m_panOffset = {};
        // LÁT A 09/02: khong xoa visuals — kho theo tài liệu, doi trang la doc key khac.
        m_hasSel = false;
        // Vung chon chu theo chi so ky tu: bo khi doi trang (khong emit — co
        // the dang o che do lien tuc, trang nay an).
        m_selAnchorPage = m_selFocusPage = -1;
        m_selAnchorChar = m_selFocusChar = -1;
        m_selRects.clear();
        m_selDragging = false;
        m_tiles.clear();
        m_tilePage = -1;
        m_tileScale = 0.0;
        m_sharpPage = -1; m_sharpImage = {};
    }
    // The final image can have a different resolution from a partial/cache
    // image on the same page. Re-evaluate whether the viewport needs sharpening.
    scheduleTiles();
    update();
}

void PdfGpuView::setSecondPage(int, const QImage&, QSizeF) {
    // GPU view is single-mode only
}

void PdfGpuView::updatePageImage(const QImage& pageImage) {
    m_loading  = false;
    m_hasImage = !pageImage.isNull();
    m_pendingMarkups.clear();
    if (!pageImage.isNull()) {
        m_pendingImage = pageImage;
        m_textureDirty = true;
    }
    update();
}

void PdfGpuView::setPlaceholder(const QImage& img) {
    m_placeholder = img;
    update();
}

void PdfGpuView::setLoadPreview(const QImage& img) {
    if (m_hasImage) return;   // da co anh that: khong ve de len
    m_loadPreview = img;
    update();
}

QSize PdfGpuView::currentPageImageSize() const {
    return m_lastImage.size();
}

qint64 PdfGpuView::bytesVectorLayer() const {
    if (!m_vecLayer) return 0;
    auto V = [](const auto& v){ return qint64(v.size()) * qint64(sizeof(v[0])); };
    return V(m_vecLayer->verts()) + V(m_vecLayer->colors()) + V(m_vecLayer->widths())
         + V(m_vecLayer->depths()) + V(m_vecLayer->clipIdx())
         + V(m_vecLayer->fillVerts()) + V(m_vecLayer->fillColors())
         + V(m_vecLayer->fillDepths()) + V(m_vecLayer->fillClipIdx());
}

void PdfGpuView::showPartial(int page, double scale, QImage img) {
    struct _SlotMs {
        QElapsedTimer t; const char* name; int pg;
        _SlotMs(const char* n, int p) : name(n), pg(p) { t.start(); }
        ~_SlotMs() { if (t.elapsed() > 50) qDebug().noquote() << "[slotms]" << name << "ms=" << t.elapsed() << "page=" << pg; }
    };
    _SlotMs _sm("gpuShowPartial", page);
    if (page != m_pageIndex) {
        qDebug() << "[GpuView] showPartial SKIP wrong page=" << page << "current=" << m_pageIndex;
        return;
    }
    if (img.isNull()) {
        qDebug() << "[GpuView] showPartial SKIP null image page=" << page;
        return;
    }
    // Only replace if resolution is meaningfully higher or we have no image yet.
    // Same tolerance as setPage (0.9): block only truly lower-res images, let
    // same-resolution content through — otherwise a re-render at the SAME size
    // (e.g. after deleting an annot) is never shown. SPEC_MARKUP_FIX_2026-08-31.
    if (m_hasImage && !m_lastImage.isNull() && img.width() < m_lastImage.width() * 0.9) {
        qDebug() << "[GpuView] showPartial SKIP lowres page=" << page
                 << "newW=" << img.width() << "lastW=" << m_lastImage.width();
        return;
    }
    if (m_panning) {
        qDebug() << "[perf] skip partial during pan page=" << page;
        m_pendingPartImg = img;
        m_pendingPartScale = scale;
        m_pendingPartPage = page;
        return;
    }
    // ponytail: keep m_loading=true so the "Loading…" overlay persists until
    // setPage()/updatePageImage() is called with the final full-resolution image.
    // If pageSizePt is empty, infer from image dimensions / scale so paintGL
    // can render the partial image immediately instead of staying gray.
    if (m_pageSizePt.isEmpty() && scale > 0.0) {
        m_pageSizePt = QSizeF(img.width() / scale, img.height() / scale);
        qDebug() << "[GpuView] WARN fallback pageSizePt from PIXEL size (wrong unit!) page=" << page
                 << "from img" << img.size() << "scale=" << scale;
    }
    m_hasImage = true;
    m_lastImage = img;
    m_lastImagePage = page;
    m_pendingImage = img;
    m_textureDirty = true;
    update();
}

void PdfGpuView::setPendingPage(int pageIndex, QSizeF pageSizePt) {
    bool samePageAndSize = (pageIndex == m_pageIndex && m_pageSizePt == pageSizePt);
    if (samePageAndSize && m_hasImage) {
        qDebug() << "[GpuView] setPendingPage SKIP same page=" << pageIndex << "size=" << pageSizePt;
        return;
    }
    bool pageChanged = (pageIndex != m_pageIndex);
    qDebug() << "[GpuView] setPendingPage idx=" << pageIndex
             << "size=" << pageSizePt << "pageChanged=" << pageChanged;
    m_pageIndex  = pageIndex;
    m_pageSizePt = pageSizePt;
    // LÁT B 09/02: giai lop vector tu kho chung theo trang vua chuyen toi (xem setPage).
    m_vecLayer = m_vecSrc ? m_vecSrc->value(m_pageIndex) : nullptr;
    if (pageChanged) {
        m_panOffset  = {};
        m_highlights.clear();
        m_currentHighlightIdx = -1;
        qDebug().noquote() << "[find] highlights cleared (page change" << m_pageIndex << "→" << pageIndex << ")";
        m_hasSel     = false;
        m_selAnchorPage = m_selFocusPage = -1;
        m_selAnchorChar = m_selFocusChar = -1;
        m_selRects.clear();
        m_selDragging = false;
        // LÁT A 09/02: khong xoa visuals — kho theo tài liệu (xem ghi chu o setPage).
        m_tiles.clear();
        m_tilePage = -1;
        m_tileScale = 0.0;
        m_sharpPage = -1; m_sharpImage = {};
        m_hasImage   = false;
        m_lastImage  = {};
        m_lastImagePage = -1;
        m_placeholder = {};
        m_loading    = true;
        m_pendingMarkups.clear();
        qDebug() << "[GpuView] setPendingPage cleared old image — showing placeholder/loading";
    }
    update();
}

void PdfGpuView::beginLoading() {
    qDebug() << "[GpuView] beginLoading page=" << m_pageIndex
             << "hasImage=" << m_hasImage
             << "pageSizePt=" << m_pageSizePt;
    m_loading = true;
    if (!m_hasImage) update();
}

void PdfGpuView::setZoom(double scale) {
    const double newZoom = qBound(0.1, scale, 10.0);
    // 🔴 LOI 3 (0921): doi zoom bang nut +/- hay o nhap % truoc day KHONG co gian
    // m_panOffset ⇒ diem duoi TAM khung nhin (pwPt/2 - pan/zoom) troi voi MOI pan!=0
    // (keo trang roi bam +/- la nhay). Nay neo DUNG nhu duong Ctrl+wheel
    // (PdfGpuView.cpp wheelEvent): giu diem tai lieu o TAM khung nhin dung yen, tuc
    // co gian m_panOffset theo ti le zoom. Fit Page goi centerPage() nen khong dinh.
    const QPointF center(width() / 2.0, height() / 2.0);
    const QPointF centerPdf = widgetToPdf(center);
    m_zoom = newZoom;
    m_panOffset += center - pdfToWidget(centerPdf);
    m_tiles.clear();
    m_tilePage = -1;
    m_tileScale = 0.0;
    m_sharpPage = -1; m_sharpImage = {};
    scheduleTiles();
    update();
}

void PdfGpuView::centerPage() {
    m_panOffset = QPointF();
    invalidateSharp();
    update();
}

QString PdfGpuView::probeZoomAnchor(double zoomFrom, double zoomTo, const QPointF& pan)
{
    // Trang A4 gia: phep do chi dung hinh hoc (pageOrigin + zoom + pan), khong can anh.
    m_pageSizePt = QSizeF(595.0, 842.0);
    m_zoom = qBound(0.1, zoomFrom, 10.0);
    m_panOffset = pan;
    m_hasImage = false;
    m_loading = false;

    const QPointF center(width() / 2.0, height() / 2.0);
    const QPointF before = widgetToPdf(center);   // doc point duoi TAM TRUOC khi setZoom
    // Mo phong BAN CU (khong gian panOffset): giu pan, chi doi zoom.
    const QPointF originOld(width() / 2.0 - m_pageSizePt.width()  * qBound(0.1, zoomTo, 10.0) / 2.0,
                            height() / 2.0 - m_pageSizePt.height() * qBound(0.1, zoomTo, 10.0) / 2.0);
    const QPointF afterOld = (center - (originOld + pan)) / qBound(0.1, zoomTo, 10.0);
    setZoom(zoomTo);                              // <-- ham dang kiem
    const QPointF after = widgetToPdf(center);    // doc point duoi TAM SAU khi setZoom
    const double devX = (after.x() - before.x()) * m_zoom;
    const double devY = (after.y() - before.y()) * m_zoom;
    const double devMax = qMax(qAbs(devX), qAbs(devY));
    const double devOldX = (afterOld.x() - before.x()) * m_zoom;
    const double devOldY = (afterOld.y() - before.y()) * m_zoom;

    QString rep;
    rep += QStringLiteral("GPUVIEW_ZOOMANCHOR pan=(%1,%2) zoom %3 -> %4 size=%5x%6\n")
               .arg(pan.x(), 0, 'f', 1).arg(pan.y(), 0, 'f', 1)
               .arg(zoomFrom, 0, 'f', 3).arg(m_zoom, 0, 'f', 3)
               .arg(width()).arg(height());
    rep += QStringLiteral("  docPt TAM TRUOC (pt) x=%1 y=%2\n")
               .arg(before.x(), 0, 'f', 3).arg(before.y(), 0, 'f', 3);
    rep += QStringLiteral("  docPt TAM SAU   (pt) x=%1 y=%2\n")
               .arg(after.x(), 0, 'f', 3).arg(after.y(), 0, 'f', 3);
    rep += QStringLiteral("  lech MOI (px) dx=%1 dy=%2 max=%3  %4\n")
               .arg(devX, 0, 'f', 3).arg(devY, 0, 'f', 3).arg(devMax, 0, 'f', 3)
               .arg(devMax < 2.0 ? QStringLiteral("PASS") : QStringLiteral("FAIL"));
    rep += QStringLiteral("  lech CU  (px) dx=%1 dy=%2 max=%3 (khong gian panOffset)\n")
               .arg(devOldX, 0, 'f', 3).arg(devOldY, 0, 'f', 3)
               .arg(qMax(qAbs(devOldX), qAbs(devOldY)), 0, 'f', 3);
    return rep;
}

void PdfGpuView::requestTiles() {
    if (!hasPageContent() || m_pageSizePt.isEmpty()) return;
    if (m_vecLayer && m_vecLayer->isReady() && m_vecLayer->pageIndex() == m_pageIndex
        && m_vecLayer->isComplete() && shouldUseVectorOverlay()) {
        m_sharpPage = -1; m_sharpImage = {};
        return;
    }
    // Vector overlay is additive (draws strokes on top of raster) — let
    // region render run normally so images/fills stay sharp underneath.
    // Heavy pages can have a smaller base than the nominal 4000px cap.
    // Compare with the actual image so a low-resolution base is sharpened
    // even when the display itself is below 4000px.
    const double baseLongPx = qMax(m_lastImage.width(), m_lastImage.height());
    const double longSidePx = qMax(m_pageSizePt.width(), m_pageSizePt.height()) * m_zoom;
    if (baseLongPx > 0 && longSidePx <= baseLongPx * 1.02) {
        // DE 23/12: anh nen du net ⇒ khong can lop net, NHUNG lop net cung zoom da dan (patch sau Delete) la moi
        // hon anh nen (anh nen con ban truoc khi xoa). Chi bo lop net khac zoom; cung zoom thi giu.
        if (!(m_sharpPage == m_pageIndex && !m_sharpImage.isNull() && qAbs(m_sharpScale - m_zoom) < 1e-6)) {
            m_sharpPage = -1; m_sharpImage = {};
        }
        update();
        return;
    }
    double pw = m_pageSizePt.width()  * m_zoom;
    double ph = m_pageSizePt.height() * m_zoom;
    QPointF orig = pageOrigin();

    double visLeft   = qMax(0.0, orig.x());
    double visTop    = qMax(0.0, orig.y());
    double visRight  = qMin((double)width(),  orig.x() + pw);
    double visBottom = qMin((double)height(), orig.y() + ph);
    if (visRight <= visLeft || visBottom <= visTop) return;

    int rx = qMax(0, (int)(visLeft  - orig.x()));
    int ry = qMax(0, (int)(visTop   - orig.y()));
    int rw = qMin((int)pw, (int)(visRight - visLeft));
    int rh = qMin((int)ph, (int)(visBottom - visTop));

    const auto viewportPx=tr::ui::sharpRenderRegion(QRect(rx,ry,rw,rh),QSize(int(pw),int(ph)));
    if(viewportPx.isEmpty())return;
    m_tilePage  = m_pageIndex;
    m_tileScale = m_zoom;
    emit tilesNeeded(m_pageIndex, m_zoom, viewportPx);
}

void PdfGpuView::scheduleTiles() {
    m_tileTimer->start(shouldUseVectorOverlay() ? 1500 : 120);
}

void PdfGpuView::setTile(int page, double scale, int col, int row, const QImage& img) {
    if (page != m_pageIndex || qAbs(scale - m_zoom) > 1e-6) return;
    // Reject stale tiles from a different zoom/request cycle
    if (page != m_tilePage || qAbs(m_tileScale - scale) > 1e-6) return;
    if (img.isNull()) return;
    m_tiles[{col, row}] = img;

    // Evict tiles farthest from viewport center when over cap
    if (m_tiles.size() > kMaxLiveTiles) {
        QPointF viewCenter(width() / 2.0, height() / 2.0);
        QPointF orig = pageOrigin();
        using DistKey = QPair<double, QPair<int,int>>;
        QList<DistKey> dists;
        dists.reserve(m_tiles.size());
        for (auto it = m_tiles.constBegin(); it != m_tiles.constEnd(); ++it) {
            int c = it.key().first, r = it.key().second;
            QPointF tc(orig.x() + c * 512.0 + 256.0, orig.y() + r * 512.0 + 256.0);
            dists.append({QPointF(tc - viewCenter).manhattanLength(), {c, r}});
        }
        std::sort(dists.begin(), dists.end(), [](const DistKey& a, const DistKey& b) {
            return a.first > b.first;
        });
        while (m_tiles.size() > kMaxLiveTiles && !dists.isEmpty())
            m_tiles.remove(dists.takeFirst().second);
    }

    update();
}

void PdfGpuView::setRegion(int page, double scale, QRect regionPx, const QImage& img) {
    if (img.isNull()) return;
    if (page != m_pageIndex) return;
    if (qAbs(scale - m_zoom) > 1e-6) return;
    // BETA-88: vung dang cho dan -> chi dan vao anh net hien co, khong thay ca anh.
    if (!m_pendingPatch.isNull() && regionPx == m_pendingPatch) {
        m_pendingPatch = QRect();
        if (applySharpPatch(page, scale, regionPx, img)) return;
    }
    m_sharpPage   = page;
    m_sharpScale  = scale;
    m_sharpRegion = regionPx;
    m_sharpImage  = img;
    update();
}

void PdfGpuView::invalidateSharp() {
    m_sharpPage  = -1;
    m_sharpImage = {};
    m_pendingPatch = QRect();   // BETA-91: yeu cau dan cu khong duoc khop voi lan render sau
    update();
    scheduleTiles();
}

void PdfGpuView::refreshKeepingSharp() {
    // Khung net cu van duoc ve (drawSharpRegion chi kiem page/scale), chi yeu cau khung moi ngay.
    // Khac invalidateSharp: khong xoa anh net, nen trang khong bi nhoe/vo o trong luc cho render.
    m_pendingPatch = QRect();
    requestTiles();
    update();
}

bool PdfGpuView::renderPending() const {
    return m_textureDirty || m_tileTimer->isActive() || m_zoomTimer->isActive();
}

void PdfGpuView::invalidateTiles() {
    m_tiles.clear();
    m_tilePage = -1;
    m_tileScale = 0.0;
    scheduleTiles();
    update();
}

void PdfGpuView::invalidateTileTextures() {
    makeCurrent();
    for (auto& tex : m_tileTexText) {
        if (tex != 0) glDeleteTextures(1, &tex);
    }
    m_tileTexText.clear();
    for (auto& tex : m_tileTexImg) {
        if (tex != 0) glDeleteTextures(1, &tex);
    }
    m_tileTexImg.clear();
    doneCurrent();
    update();
}

void PdfGpuView::addPendingMarkup(AnnotTool tool, const AnnotStyle& style,
                                  QPointF a, QPointF b, const QVector<QPointF>& freehand) {
    PendingMarkup pm;
    pm.tool = tool;
    pm.color = style.strokeColor;
    pm.width = style.strokeWidth;
    pm.fill = style.fillColor;
    pm.a = a; pm.b = b; pm.freehand = freehand;
    m_pendingMarkups.append(pm);
    update();
}

void PdfGpuView::clearPendingMarkups() {
    m_pendingMarkups.clear();
    update();
}

void PdfGpuView::setViewMode(ViewMode mode) {
    m_viewMode = mode;
    update();
}

void PdfGpuView::setDarkMode(bool dark) {
    m_darkMode = dark;
    m_ssLayerUid = 0;
    update();
}

void PdfGpuView::setTool(ViewTool tool) {
    if (m_sigPickMode) { m_sigPickMode = false; m_sigActive = false; }
    m_tool = tool;
    m_hasSel = false;
    m_selDragging = false;
    m_selecting = false;   // dung marquee (translate) khi doi cong cu
    m_drawingShape = false;
    m_drawingFreehand = false;
    m_freehandPoints.clear();
    m_marquee = false;
    if (tool != ViewTool::SelectText)
        clearTextSelectionInternal();   // roi Select thi bo vung chon
    m_panning = false;
    updateViewCursor(m_lastHoverPos);
    update();
}

void PdfGpuView::clearTextSelection() {
    clearTextSelectionInternal();
    update();
}

void PdfGpuView::setSelectionRects(const QList<QRectF>& dispRects) {
    m_selRects = dispRects;
    update();
}

void PdfGpuView::clearSelectionRects() {
    m_selRects.clear();
    update();
}

// ── Chon chu theo chi so ky tu (SPEC_TEXTSEL_ADOBE) ──────────────────────────

bool PdfGpuView::resolvePageSpacePos(const QPointF& widgetPos, QPointF* pagePt,
                                     bool load) const {
    if (!m_linksDoc || !m_linksDoc->isOpen() || !hasPageContent() || m_pageSizePt.isEmpty())
        return false;
    // widgetToPdf = toa do hien thi (Y-down, goc trai tren).
    const QPointF disp = widgetToPdf(widgetPos);
    // mouseMove chi doc dem (khong nap); press duoc phep nap.
    const TextSelection::PageInfo info = load
        ? TextSelection::pageFor(m_linksDoc->raw(), m_pageIndex)
        : TextSelection::pageForCached(m_linksDoc->raw(), m_pageIndex);
    if (!info.tp) return false;   // trang chua san — khong xac dinh toa do
    *pagePt = TextSelection::dispToPagePt(info, disp);
    return true;
}

void PdfGpuView::beginTextSelection(const QPointF& widgetPos, int clickCount) {
    QPointF pagePt;
    if (!resolvePageSpacePos(widgetPos, &pagePt, /*load=*/true)) {
        clearTextSelectionInternal();
        update();
        return;
    }
    const TextSelection::PageInfo info = TextSelection::pageFor(m_linksDoc->raw(), m_pageIndex);
    const double tolX = 4.0 / m_zoom;
    const double tolY = 6.0 / m_zoom;
    int idx = TextSelection::charIndexAt(info.tp, pagePt.x(), pagePt.y(), tolX, tolY);
    if (idx < 0)
        idx = TextSelection::nearestCharAt(info.tp, pagePt.x(), pagePt.y(), tolY);
    if (idx < 0) {
        clearTextSelectionInternal();
        m_marquee = true;       // vung rong (khong co chu): keo = chon khung markup
        m_marqStart = m_marqEnd = widgetPos;
        update();
        return;
    }
    if (clickCount >= 3) {
        int s = 0, c = 0;
        TextSelection::lineRange(info.tp, idx, &s, &c);
        m_selAnchorPage = m_pageIndex; m_selAnchorChar = s;
        m_selFocusPage  = m_pageIndex; m_selFocusChar  = s + c - 1;
    } else if (clickCount == 2) {
        int s = 0, c = 0;
        TextSelection::wordRange(info.tp, idx, &s, &c);
        m_selAnchorPage = m_pageIndex; m_selAnchorChar = s;
        m_selFocusPage  = m_pageIndex; m_selFocusChar  = s + c - 1;
    } else {
        m_selAnchorPage = m_pageIndex; m_selAnchorChar = idx;
        m_selFocusPage  = m_pageIndex; m_selFocusChar  = idx;
    }
    m_selClickGesture = (clickCount >= 2);
    m_selDragging = true;
    emitSelectionState();
    update();
}

void PdfGpuView::updateTextSelectionFocus(const QPointF& widgetPos) {
    QPointF pagePt;
    if (!resolvePageSpacePos(widgetPos, &pagePt)) return;
    const TextSelection::PageInfo info = TextSelection::pageForCached(m_linksDoc->raw(), m_pageIndex);
    const double tolX = 4.0 / m_zoom;
    const double tolY = 6.0 / m_zoom;
    int idx = TextSelection::charIndexAt(info.tp, pagePt.x(), pagePt.y(), tolX, tolY);
    if (idx < 0)
        idx = TextSelection::nearestCharAt(info.tp, pagePt.x(), pagePt.y(), tolY);
    if (idx < 0) return;   // keo qua vung trong: giu focus cu
    m_selFocusPage = m_pageIndex;
    m_selFocusChar = idx;
    emitSelectionState();
    update();
}

void PdfGpuView::emitSelectionState() {
    emit textSelectionChanged(m_selAnchorPage, m_selAnchorChar,
                              m_selFocusPage, m_selFocusChar);
}

void PdfGpuView::clearTextSelectionInternal() {
    m_selAnchorPage = m_selFocusPage = -1;
    m_selAnchorChar = m_selFocusChar = -1;
    m_selRects.clear();
    m_selClickGesture = false;
    emit textSelectionCleared();
}

bool PdfGpuView::hasSelectableTextAt(const QPointF& widgetPos) {
    bool overText = false;
    QPointF pagePt;
    if (resolvePageSpacePos(widgetPos, &pagePt)) {
        const TextSelection::PageInfo info = TextSelection::pageForCached(m_linksDoc->raw(), m_pageIndex);
        const double tolX = 4.0 / m_zoom;
        const double tolY = 6.0 / m_zoom;
        const int idx = TextSelection::charIndexAtTry(info.tp, pagePt.x(), pagePt.y(), tolX, tolY);
        overText = idx >= 0;
    }
    return overText;
}

bool PdfGpuView::event(QEvent* event) {
    if (event->type() == QEvent::DynamicPropertyChange
        && static_cast<QDynamicPropertyChangeEvent*>(event)->propertyName() == "contentEditActive")
        updateViewCursor(m_lastHoverPos);
    return QOpenGLWidget::event(event);
}

void PdfGpuView::updateViewCursor(const QPointF& widgetPos) {
    const bool editing = property("contentEditActive").toBool();
    const bool overMarkup = !editing && m_markupHit && hasPageContent()
        && m_markupHit(m_pageIndex, widgetToPdf(widgetPos));
    auto shape = ViewCursorPolicy::shapeFor(editing, overMarkup || m_hoveringLink,
                                           m_panning || m_draggingAnnot || m_resizingCorner >= 0,
                                           editing && property("contentEditHoverObject").toBool());
    if (!editing && !m_panning && !m_draggingAnnot && m_resizingCorner < 0) {
        if (m_sigPickMode || (m_tool != ViewTool::Pan && m_tool != ViewTool::SelectText))
            shape = Qt::CrossCursor;
        else if (m_selecting || (m_tool == ViewTool::SelectText && !overMarkup
                 && !m_hoveringLink && hasSelectableTextAt(widgetPos)))
            shape = Qt::IBeamCursor;
    }
    setCursor(shape);
}

void PdfGpuView::beginSignaturePick() {
    m_sigPickMode = true;
    m_sigActive = false;
    updateViewCursor(m_lastHoverPos);
    update();
}

void PdfGpuView::setSelectedAnnot(const QRectF& rectPdf) {
    m_dragPixelDelta = QPointF();
    m_selRect = rectPdf;
    m_hasSel = true;
    update();
}

void PdfGpuView::setSelectResizable(bool on) {
    m_selResizable = on;
    update();
}

void PdfGpuView::clearSelectedAnnot() {
    m_groupRects.clear();
    m_groupUids.clear();
    m_hasSel = false;
    m_selResizable = false;
    m_resizingCorner = -1;
    clearDragTarget();
    update();
}

void PdfGpuView::setDragTarget(const QString& uid, const QString& ghostText,
                               float fontSizePt, const QColor& ghostColor) {
    m_dragUid     = uid;
    Q_UNUSED(ghostText)
    Q_UNUSED(fontSizePt)
    Q_UNUSED(ghostColor)
}

void PdfGpuView::clearDragTarget() {
    m_dragUid.clear();
}

void PdfGpuView::setDragNote(const QRectF& rPt) {
    m_dragNoteRect = rPt;
    m_dragNoteOffsetPt = QPointF();
    update();
}

void PdfGpuView::clearDragState() {
    m_dragPixelDelta = QPointF();
    m_dragNoteRect = QRectF();
    m_dragNoteOffsetPt = QPointF();
    m_dragUid.clear();
    m_resizingCorner = -1;
    update();
}

// ── Resize handles (Insert Image, SPEC_INSERT_IMAGE_2026-08-30) ───────────────
// m_selRect o toa do hien thi (Y-down) = khong gian pdfToWidget (chi chia zoom).

QPointF PdfGpuView::selHandlePos(int corner) const {
    const QRectF r = m_selRect;
    switch (corner) {
        case 1: return QPointF(r.right(), r.top());
        case 2: return QPointF(r.right(), r.bottom());
        case 3: return QPointF(r.left(),  r.bottom());
        default: return QPointF(r.left(), r.top());
    }
}

int PdfGpuView::handleAt(const QPointF& dispPt) const {
    if (!m_hasSel || !m_selResizable) return -1;
    const double tol = 8.0 / m_zoom;   // 8 px (widget) duoi con tro
    for (int c = 0; c < 4; ++c) {
        const QPointF h = selHandlePos(c);
        if (qAbs(dispPt.x() - h.x()) <= tol && qAbs(dispPt.y() - h.y()) <= tol)
            return c;
    }
    return -1;
}

QRectF PdfGpuView::resizeRectFor(int corner, const QPointF& drag, bool keepAspect) const {
    const QRectF orig = m_resizeOrigRect;
    // goc doi dien (anchor) giu nguyen
    const QPointF anchor = selHandlePos((corner + 2) % 4);
    const double kMin = 20.0 / m_zoom;   // 20 pt toi thieu (he hien thi = PDD pt)
    const double kAspect = orig.height() / qMax(0.1, orig.width());

    double w = drag.x() - anchor.x();
    double h = drag.y() - anchor.y();
    if (keepAspect) {
        const bool dir = (w * h >= 0.0);         // keo cheo xuong -> cung dau voi x
        const double hw = qMax(qAbs(w), kMin);
        w = (w >= 0.0 ? 1.0 : -1.0) * hw;
        h = (dir ? (w >= 0.0 ? 1.0 : -1.0) : (w >= 0.0 ? -1.0 : 1.0)) * hw * kAspect;
    }
    // Rect moi: tu anchor den goc dang keo (gio ty le duoc tinh o tren).
    QRectF nr = QRectF(anchor, QPointF(anchor.x() + w, anchor.y() + h)).normalized();
    if (nr.width()  < kMin) { double c = nr.center().x(); nr.setLeft(c - kMin / 2); nr.setRight(c + kMin / 2); }
    if (nr.height() < kMin) { double c = nr.center().y(); nr.setTop(c - kMin / 2);  nr.setBottom(c + kMin / 2); }
    return nr;
}

void PdfGpuView::setHighlights(const QList<QRectF>& rects) {
    m_highlights = rects;
    m_currentHighlightIdx = -1;
    update();
}

void PdfGpuView::setHighlights(const QList<QRectF>& all, int currentIdx) {
    m_highlights = all;
    m_currentHighlightIdx = currentIdx;
    update();
}

void PdfGpuView::clearHighlights() {
    m_highlights.clear();
    m_currentHighlightIdx = -1;
    update();
}



void PdfGpuView::setAnnotVisuals(const QList<AnnotVisual>&) {
    // LÁT A 09/02: visuals da nam trong kho duy nhat DocTab::visualsCache — day chi la
    // lenh ve lai. Khong con ban chép rieng trong view.
    update();
}

void PdfGpuView::clearAnnotVisuals() {
    // LÁT A 09/02: khong con gi de ma xoa — chi ve lai (view loc theo paintByOverlay).
    update();
}

// ── Coordinate helpers ────────────────────────────────────────────────────────

void PdfGpuView::centerOnPageRect(const QRectF& rectDisp) {
    double pw = m_pageSizePt.width()  * m_zoom;
    double ph = m_pageSizePt.height() * m_zoom;
    QPointF c = rectDisp.center();
    m_panOffset = QPointF(pw / 2.0 - c.x() * m_zoom,
                          ph / 2.0 - c.y() * m_zoom);
    update();
}

void PdfGpuView::flashRect(const QRectF& rectDisp) {
    m_flashRect = rectDisp.normalized();
    m_flashClock.restart();
    m_flashTimer->start();
    update();
}

QPointF PdfGpuView::widgetToPdf(const QPointF& wp) const {
    return (wp - pageOrigin()) / m_zoom;
}

QPointF PdfGpuView::pdfToWidget(const QPointF& pp) const {
    return pp * m_zoom + pageOrigin();
}

QRectF PdfGpuView::pdfRectToWidget(const QRectF& r) const {
    return QRectF(pdfToWidget(r.topLeft()), pdfToWidget(r.bottomRight()));
}

// ── Input ─────────────────────────────────────────────────────────────────────

void PdfGpuView::keyPressEvent(QKeyEvent* e) {
    if (m_sigPickMode && e->key() == Qt::Key_Escape) {
        m_sigPickMode = false; m_sigActive = false; updateViewCursor(m_lastHoverPos); update();
        return;
    }
    QOpenGLWidget::keyPressEvent(e);
}

void PdfGpuView::wheelEvent(QWheelEvent* e) {
    if (e->modifiers() & Qt::ControlModifier) {
        double delta   = e->angleDelta().y() / 1200.0;
        double newZoom = qBound(0.1, m_zoom + delta, 10.0);
        if (qAbs(newZoom - m_zoom) < 1e-6) return;

        QPointF cursorPdf = widgetToPdf(e->position());
        m_zoom = newZoom;
        QPointF newWidget = pdfToWidget(cursorPdf);
        m_panOffset += e->position() - newWidget;

        m_tiles.clear();
        m_tilePage = -1;
        m_tileScale = 0.0;
        m_sharpPage = -1; m_sharpImage = {};
        scheduleTiles();
        update();
        m_zoomTimer->start();
    } else {
        double dy = e->angleDelta().y() * 0.6;
        double pageHpx = m_pageSizePt.height() * m_zoom;

        // Debounce flips with a short time cooldown so one wheel gesture flips one
        // page. Time-based (not a loading flag) so it can never get stuck.
        auto canFlip = [this]{
            return !m_flipCooldown.isValid() || m_flipCooldown.elapsed() > 220;
        };

        if (pageHpx <= height() + 1.0) {
            // Fitted page: a single notch flips.
            if (canFlip()) {
                if (dy > 0)      { m_flipCooldown.restart(); emit scrolledToPage(m_pageIndex - 1); }
                else if (dy < 0) { m_flipCooldown.restart(); emit scrolledToPage(m_pageIndex + 1); }
            }
            e->accept();
            return;
        }

        // Taller page: pan, and flip when scrolled past the edge.
        m_panOffset.ry() += dy;
        double margin = qMax(height() * 0.12,
                             (pageHpx > height())
                                 ? (pageHpx - height()) / 2.0 + height() * 0.05
                                 : pageHpx * 0.12);
        if (m_panOffset.y() > margin && canFlip()) {
            m_flipCooldown.restart();
            m_panOffset.setY(0.0);
            emit scrolledToPage(m_pageIndex - 1);
        } else if (m_panOffset.y() < -margin && canFlip()) {
            m_flipCooldown.restart();
            m_panOffset.setY(0.0);
            emit scrolledToPage(m_pageIndex + 1);
        }
        update();
    }
}

bool PdfGpuView::tryBeginAnnotDrag(const QPointF& pos) {
    // Insert Image: bam trung tay nam goc cua Stamp dang chon => co gian.
    if (m_hasSel && m_selResizable) {
        const int corner = handleAt(widgetToPdf(pos));
        if (corner >= 0) {
            m_resizingCorner = corner;
            m_resizeOrigRect = m_selRect;
            m_dragPixelDelta = QPointF();
            m_dragNoteRect = QRectF();
            m_dragNoteOffsetPt = QPointF();
            return true;
        }
    }
    if (m_hasSel) {
        QPointF a = pdfToWidget(m_selRect.topLeft());
        QPointF b = pdfToWidget(m_selRect.bottomRight());
        QRectF wsel = QRectF(a, b).normalized().adjusted(-3, -3, 3, 3);
        if (wsel.contains(pos)) {
            m_draggingAnnot = true;
            m_dragStart = pos;
            m_dragOrigRect = m_selRect;
            m_dragPixelDelta = QPointF(0, 0);
            m_dragNoteRect = m_dragOrigRect;
            m_dragNoteOffsetPt = QPointF();
            return true;
        }
    }
    return false;
}

void PdfGpuView::setSelectedGroup(const QList<QRectF>& rectsDisp, const QStringList& uids) {
    m_groupRects = rectsDisp;
    m_groupUids = QSet<QString>(uids.begin(), uids.end());
    update();
}

// T16 (GOP 18/12 muc 4): chuot phai (va phim Menu) mo menu annotation o day, cung mo hinh voi ContinuousView::contextMenuEvent.
// Chuot phai voi copy selection da xu ly o mousePressEvent: bo qua o day de khong mo 2 menu.
void PdfGpuView::contextMenuEvent(QContextMenuEvent* e) {
    if (!hasPageContent()) { e->ignore(); return; }
    if (m_tool == ViewTool::SelectText && m_selAnchorChar >= 0) { e->accept(); return; }
    e->accept();
    emit annotationContextRequested(m_pageIndex, widgetToPdf(QPointF(e->pos())), e->globalPos());
}

void PdfGpuView::mousePressEvent(QMouseEvent* e) {
    const auto cursorGuard = qScopeGuard([this, e] { updateViewCursor(e->position()); });
    if (m_sigPickMode && e->button() == Qt::LeftButton) {
        m_sigActive = true;
        m_sigStart = e->position();
        m_sigEnd = e->position();
        update();
        return;
    }
    // Luat Bluebeam (15/12): khi cong cu VE dang bat, press trai LUON mo net moi,
    // khong di qua link/hit-test/chon/keo markup co san.
    if (e->button() == Qt::LeftButton && hasPageContent()
        && (m_tool == ViewTool::Line || m_tool == ViewTool::Arrow ||
            m_tool == ViewTool::Rectangle || m_tool == ViewTool::Ellipse ||
            m_tool == ViewTool::Cloud || m_tool == ViewTool::FreeText ||
            m_tool == ViewTool::Highlight)) {
        m_drawingShape = true;
        m_shapeStart = e->position();
        m_shapeEnd = e->position();
        return;
    }
    // Link: chi khi tool la Pan hoac Select, khong bat Ctrl. Bam vao link thi
    // di theo link truoc khi bat dau pan/chon chu (SPEC_PDF_LINKS muc 3).
    if ((m_tool == ViewTool::Pan || m_tool == ViewTool::SelectText)
        && e->button() == Qt::LeftButton && hasPageContent()) {
        if (tryActivateLink(e)) return;
    }
    if (hasPageContent()) {
        if (e->button() == Qt::RightButton) {
            if (m_tool == ViewTool::SelectText && m_selAnchorChar >= 0) {
                emit copySelectionRequested(e->globalPosition().toPoint());
                return;
            }
            // T16 (GOP 18/12 muc 4): menu annotation mo o contextMenuEvent (khong o day) de chi co 1 menu
            // khi Edit bat (EditSelectionUi bat ContextMenu va mo menu rieng).
            return;
        }
    }
    if (m_tool == ViewTool::Pan && hasPageContent()) {
        if (e->button() == Qt::LeftButton) {
            if (tryBeginAnnotDrag(e->position())) return;
            emit annotationPickRequested(m_pageIndex, widgetToPdf(e->position()));
        }
    }
    if (e->button() == Qt::LeftButton && hasPageContent()) {
        if (m_tool == ViewTool::PlaceNote) {
            emit noteRequested(m_pageIndex, widgetToPdf(e->position()));
            return;
        }
        if (m_tool == ViewTool::Freehand) {
            m_drawingFreehand = true;
            m_freehandPoints.clear();
            m_freehandPoints.append(widgetToPdf(e->position()));
            m_freehandLastWidgetPt = e->position();
            return;
        }
    }
    // Select tool: left drag = select text by CHAR INDEX (no modifier needed).
    if (m_tool == ViewTool::SelectText && e->button() == Qt::LeftButton && hasPageContent()) {
        m_marqMods = (e->modifiers() & Qt::ControlModifier ? Marquee::Add : 0)
                   | (e->modifiers() & Qt::ShiftModifier ? Marquee::Inside : 0);
        if (!(m_marqMods & Marquee::Add) && tryBeginAnnotDrag(e->position())) return;   // keo markup/nhom dang chon
        if (!(m_marqMods & Marquee::Add) && m_markupHit && m_markupHit(m_pageIndex, widgetToPdf(e->position()))) {
            emit annotationPickRequested(m_pageIndex, widgetToPdf(e->position()));   // bam markup => chon don (roi keo duoc ngay)
            tryBeginAnnotDrag(e->position());
            return;
        }
        if (m_marqMods & Marquee::Add) {   // Ctrl+keo = khung cong them, ke ca khi bat dau tren chu
            clearTextSelectionInternal();
            m_marquee = true; m_marqStart = m_marqEnd = e->position();
            update();
            return;
        }
        if (m_clickValid && m_clickClock.elapsed() > QApplication::doubleClickInterval())
            m_clickValid = false;
        m_clickClock.restart();
        m_clickValid = true;
        beginTextSelection(e->position(), 1);
        return;
    }
    // Alt+Left drag = text selection for translation
    if ((e->modifiers() & Qt::AltModifier) && e->button() == Qt::LeftButton) {
        m_selecting = true;
        m_selStart  = e->position();
        m_selEnd    = e->position();
        update();
        return;
    }
    if (e->button() == Qt::LeftButton || e->button() == Qt::MiddleButton) {
        m_panning      = true;
        m_lastMousePos = e->position();
    }
}

void PdfGpuView::mouseMoveEvent(QMouseEvent* e) {
    const auto cursorGuard = qScopeGuard([this, e] { updateViewCursor(e->position()); });
    // B3 (SPEC_DC): kich thuoc trang hien o goc duoi-trai khi re chuot, tu an 2 s.
    if (m_sizeBadge && !m_pageSizePt.isEmpty())
        m_sizeBadge->flash(this, QStringLiteral("%1 × %2 mm")
            .arg(qRound(m_pageSizePt.width() * 25.4 / 72.0))
            .arg(qRound(m_pageSizePt.height() * 25.4 / 72.0)));
    if (m_sigPickMode && m_sigActive) {
        m_sigEnd = e->position();
        update();
        return;
    }
    // Insert Image: keo tay nam goc de co gian (Shift = tu do, giu ty le mac dinh).
    if (m_resizingCorner >= 0) {
        const QPointF dispPt = widgetToPdf(e->position());
        const bool keep = !(e->modifiers() & Qt::ShiftModifier);
        m_selRect = resizeRectFor(m_resizingCorner, dispPt, keep);
        update();
        return;
    }
    if (m_draggingAnnot) {
        QPointF d = (e->position() - m_dragStart) / m_zoom;
        m_selRect = m_dragOrigRect.translated(d);
        m_dragPixelDelta = e->position() - m_dragStart;
        m_dragNoteOffsetPt = d;
        update();
        return;
    }
    if (m_drawingShape) {
        m_shapeEnd = e->position();
        if ((e->modifiers() & Qt::ShiftModifier) &&
            (m_tool == ViewTool::Line || m_tool == ViewTool::Arrow)) {
            const double kPi = 3.14159265358979323846;
            QPointF d = m_shapeEnd - m_shapeStart;
            double len = std::hypot(d.x(), d.y());
            if (len > 0.0) {
                double ang = std::atan2(d.y(), d.x());
                double step = kPi / 4.0;
                double snapped = std::round(ang / step) * step;
                m_shapeEnd = m_shapeStart + QPointF(std::cos(snapped) * len,
                                                    std::sin(snapped) * len);
            }
        }
        update();
        return;
    }
    if (m_drawingFreehand) {
        QPointF cur = e->position();
        if (m_freehandPoints.isEmpty() || (cur - m_freehandLastWidgetPt).manhattanLength() > 2.0) {
            m_freehandPoints.append(widgetToPdf(cur));
            m_freehandLastWidgetPt = cur;
        }
        update();
        return;
    }
    if (m_marquee) {
        m_marqEnd = e->position();
        update();
        return;
    }
    if (m_selDragging) {
        updateTextSelectionFocus(e->position());
        return;
    }
    if (m_selecting) {
        m_selEnd = e->position();
        update();
        return;
    }
    if (m_panning) {
        m_panOffset   += e->position() - m_lastMousePos;
        m_lastMousePos = e->position();
        update();
        return;
    }
    m_lastHoverPos = e->position();
    updateLinkHover(e->position());
}

void PdfGpuView::mouseReleaseEvent(QMouseEvent* e) {
    const auto cursorGuard = qScopeGuard([this, e] { updateViewCursor(e->position()); });
    if (m_sigPickMode && m_sigActive && e->button() == Qt::LeftButton) {
        m_sigActive = false;
        m_sigPickMode = false;
        double dx = qAbs(m_sigEnd.x() - m_sigStart.x());
        double dy = qAbs(m_sigEnd.y() - m_sigStart.y());
        if (dx < 8.0 || dy < 8.0) { update(); return; }
        QPointF a = widgetToPdf(m_sigStart);
        QPointF b = widgetToPdf(m_sigEnd);
        double L = qMin(a.x(), b.x());
        double R = qMax(a.x(), b.x());
        double topY = qMin(a.y(), b.y());
        double botY = qMax(a.y(), b.y());
        double Wd = R - L;
        double Hd = botY - topY;
        double pageH = m_pageSizePt.height();
        double pageW = m_pageSizePt.width();
        QRectF rectPt(qMax(0.0, L), qMax(0.0, pageH - botY), qMin(Wd, pageW), qMin(Hd, pageH));
        rectPt.translate(m_pageBoxOrigin);
        emit signatureRectPicked(m_pageIndex, rectPt);
        update();
        return;
    }
    if (m_resizingCorner >= 0 && e->button() == Qt::LeftButton) {
        m_resizingCorner = -1;
        m_dragPixelDelta = QPointF();
        m_dragNoteRect = QRectF();
        m_dragNoteOffsetPt = QPointF();
        update();
        // Chi ghi vao PDF khi KET THUC keo (spec: khong ghi moi khung hinh).
        if (m_hasSel)
            emit annotationResizeRequested(m_pageIndex, m_selRect);
        return;
    }
    if (m_marquee && e->button() == Qt::LeftButton) {
        m_marquee = false;
        const QPointF a = widgetToPdf(m_marqStart), b = widgetToPdf(e->position());
        if ((e->position() - m_marqStart).manhattanLength() <= 4) {
            if (!(m_marqMods & Marquee::Add)) emit annotationPickRequested(m_pageIndex, a);   // bam vung trong = bo chon
        } else {
            emit annotationMarqueeRequested(m_pageIndex, QRectF(a, b).normalized(), m_marqMods);
        }
        update();
        return;
    }
    if (m_draggingAnnot) {
        m_draggingAnnot = false;
        m_dragPixelDelta = QPointF();
        m_dragNoteRect = QRectF();
        m_dragNoteOffsetPt = QPointF();
        m_dragUid.clear();
        update();
        double dx = (e->position().x() - m_dragStart.x()) / m_zoom;
        double dy = -(e->position().y() - m_dragStart.y()) / m_zoom;
        if (qAbs(dx) > 1.0 || qAbs(dy) > 1.0)
            emit annotationMoveRequested(m_pageIndex, dx, dy);
        return;
    }
    if (m_drawingShape) {
        if (e->button() == Qt::LeftButton) {
            m_drawingShape = false;
            QPointF startPdf = widgetToPdf(m_shapeStart);
            QPointF endPdf   = widgetToPdf(m_shapeEnd);
            if (m_tool == ViewTool::FreeText) {
                QRectF r = ((endPdf - startPdf).manhattanLength() > 5.0)
                           ? QRectF(startPdf, endPdf).normalized()
                           : QRectF(startPdf, QSizeF(160.0, 40.0));
                emit textBoxRequested(m_pageIndex, r);
            } else if ((endPdf - startPdf).manhattanLength() > 5.0) {
                AnnotTool at = AnnotTool::Line;
                switch (m_tool) {
                    case ViewTool::Arrow:     at = AnnotTool::Arrow; break;
                    case ViewTool::Rectangle: at = AnnotTool::Rectangle; break;
                    case ViewTool::Ellipse:   at = AnnotTool::Ellipse; break;
                    case ViewTool::Cloud:     at = AnnotTool::Cloud; break;
                    case ViewTool::Highlight: at = AnnotTool::Highlight; break;
                    default:                  at = AnnotTool::Line; break;
                }
                emit shapeCommitRequested(m_pageIndex, at, startPdf, endPdf);
            }
        } else {
            m_drawingShape = false;
        }
        update();
        return;
    }
    if (m_drawingFreehand) {
        m_drawingFreehand = false;
        if (m_freehandPoints.size() >= 2)
            emit freehandCommitRequested(m_pageIndex, m_freehandPoints);
        m_freehandPoints.clear();
        update();
        return;
    }
    if (m_selDragging && e->button() == Qt::LeftButton) {
        if (m_selClickGesture)
            m_selClickGesture = false;   // nhay dup/ba: giu nguyen vung chon
        else
            updateTextSelectionFocus(e->position());
        m_selDragging = false;
        return;
    }
    if (m_selecting && e->button() == Qt::LeftButton) {
        m_selecting = false;

        QPointF p0(qMin(m_selStart.x(), m_selEnd.x()), qMin(m_selStart.y(), m_selEnd.y()));
        QPointF p1(qMax(m_selStart.x(), m_selEnd.x()), qMax(m_selStart.y(), m_selEnd.y()));

        // Ensure minimum height so a horizontal drag still captures a line of text
        const double kMinH = 18.0 * m_zoom;
        if (p1.y() - p0.y() < kMinH) {
            double mid = (p0.y() + p1.y()) / 2.0;
            p0.setY(mid - kMinH / 2.0);
            p1.setY(mid + kMinH / 2.0);
        }

        update();

        if (hasPageContent() && !m_pageSizePt.isEmpty() && (p1.x() - p0.x()) > 2.0) {
            // widgetToPdf: (widget - pageOrigin) / zoom  →  (x from page-left, y from page-top)
            // PDF coords: y=0 at bottom, increasing upward
            QPointF pdf0 = widgetToPdf(p0);
            QPointF pdf1 = widgetToPdf(p1);
            double  pageH = m_pageSizePt.height();
            // Flip y: pdf_y = pageH - widget_y_from_top
            double pdfYtop = pageH - pdf0.y();  // larger PDF y (upper edge)
            double pdfYbot = pageH - pdf1.y();  // smaller PDF y (lower edge)
            // QRectF: x=left, y=smaller PDF y (.top()), w, h — matches MainWindow handler
            QRectF pageRect(pdf0.x(), pdfYbot, pdf1.x() - pdf0.x(), pdfYtop - pdfYbot);
            pageRect.translate(m_pageBoxOrigin);
            // Marquee nay chi con cho translate (Alt+drag); Select da dung
            // char-index (SPEC_TEXTSEL_ADOBE) nen khong vao day.
            emit textRegionSelected(m_pageIndex, pageRect, e->globalPosition().toPoint());
        }
        return;
    }
    m_panning = false;
    if (!m_pendingPartImg.isNull() && m_pendingPartPage == m_pageIndex) {
        qDebug() << "[perf] flush pending partial after pan page=" << m_pageIndex;
        showPartial(m_pendingPartPage, m_pendingPartScale, m_pendingPartImg);
        m_pendingPartImg = {};
        m_pendingPartPage = -1;
        m_pendingPartScale = 0.0;
    }
    update();
}

void PdfGpuView::mouseDoubleClickEvent(QMouseEvent* e) {
    if (m_tool == ViewTool::SelectText && e->button() == Qt::LeftButton && hasPageContent()) {
        // Nhay ba = dblclick thu 2 lien tiep trong doubleClickInterval.
        const bool isTriple = m_clickValid
            && m_clickClock.elapsed() <= QApplication::doubleClickInterval();
        m_clickClock.restart();
        m_clickValid = true;
        beginTextSelection(e->position(), isTriple ? 3 : 2);
        return;
    }
    QOpenGLWidget::mouseDoubleClickEvent(e);
}

// ── Link hover / click (SPEC_PDF_LINKS) ──────────────────────────────────────

void PdfGpuView::updateLinkHover(const QPointF& widgetPos) {
    const bool linkTool = (m_tool == ViewTool::Pan || m_tool == ViewTool::SelectText);
    QString hoverTxt;
    if (linkTool && m_linksDoc && m_linksDoc->isOpen() && hasPageContent()) {
        const QPointF dispPt = widgetToPdf(widgetPos);
        QElapsedTimer _lt; _lt.start();
        const PdfLinks::CachedPage cp = PdfLinks::cachedForPage(m_linksDoc->raw(), m_pageIndex);
        // T14 (GOP 18/12): khong ghi log moi MouseMove (flush dia dong bo tren duong nong).
        Q_UNUSED(_lt);
        if (!cp.ready) {
            // Chua tinh link: KHONG chan giao dien, xep viec tinh nen.
            PdfLinks::requestPage(m_linksDoc->raw(), m_pageIndex);
        } else {
            const int li = PdfLinks::linkAt(cp.links, dispPt, cp.info);
            if (li >= 0) {
                // Link LAUNCH/REMOTEGOTO khong co uri va dest: khong doi con tro.
                if (!cp.links[li].uri.isEmpty() || cp.links[li].destPage >= 0)
                    hoverTxt = cp.links[li].uri.isEmpty()
                        ? QString("Page %1").arg(cp.links[li].destPage + 1) : cp.links[li].uri;
            }
        }
    }

    if (hoverTxt.isEmpty()) {
        if (m_hoveringLink) {
            m_hoveringLink = false;
            emit linkHovered(QString());
        }
    } else {
        if (!m_hoveringLink) {
            m_hoveringLink = true;
        }
        emit linkHovered(hoverTxt);
    }
}

// Link tinh xong: neu con tro van dang nam tren widget thi chay lai hover de
// hien ban tay ngay, khong can re chuot (SPEC_NO_SYNC_PAGELOAD muc 1).
void PdfGpuView::onLinksReady(quintptr doc, int pageIndex)
{
    if (pageIndex != m_pageIndex) return;
    if (!m_linksDoc || reinterpret_cast<quintptr>(m_linksDoc->raw()) != doc) return;
    if (!underMouse()) return;
    updateLinkHover(m_lastHoverPos);
    updateViewCursor(m_lastHoverPos);
}

bool PdfGpuView::tryActivateLink(QMouseEvent* e) {
    if (!m_linksDoc || !m_linksDoc->isOpen()) return false;
    const QPointF dispPt = widgetToPdf(e->position());
    const PdfLinks::CachedPage cp = PdfLinks::cachedForPage(m_linksDoc->raw(), m_pageIndex);
    if (!cp.ready) {
        // Chua co dem: KHONG tra link, xu ly nhu binh thuong (Pan/Select).
        // Khong duoc "cho cho co dem roi moi xu ly" — cho la dung hinh.
        PdfLinks::requestPage(m_linksDoc->raw(), m_pageIndex);
        return false;
    }
    const int li = PdfLinks::linkAt(cp.links, dispPt, cp.info);
    if (li >= 0) {
        emit linkActivated(m_pageIndex, cp.links[li]);
        return true;
    }
    return false;
}

// ── Vector overlay ──────────────────────────────────────────────────────────

void PdfGpuView::setVectorLayer(std::shared_ptr<VectorLayer> /*layer*/) {
    // LÁT B 09/02: nguon duy nhat la kho lop vector theo tai lieu (DocTab::vecLayers).
    // Tham so `layer` bi BO (giu nguyen chu ky de khoi sua moi cho goi); m_vecLayer luon
    // duoc giai theo trang dang hien cua view => Single thay dung thu ma Continuous da
    // nap, khong con "hai kho lech nhau" nua.
    m_vecLayer = m_vecSrc ? m_vecSrc->value(m_pageIndex) : nullptr;
    qDebug().noquote() << "[vector] setVectorLayer page=" << m_pageIndex
                       << "ready=" << (m_vecLayer && m_vecLayer->isReady());
    m_vecUploadedPage = -1;
    m_ssLayerUid = 0;
    if (!m_vecLayer && m_vecVao) {
        makeCurrent();
        QOpenGLContext* cur = QOpenGLContext::currentContext();
        QOpenGLExtraFunctions* glx = cur ? cur->extraFunctions() : nullptr;
        if (glx) glx->glDeleteVertexArrays(1, &m_vecVao);
        if (m_vecVboPos) glDeleteBuffers(1, &m_vecVboPos);
        if (m_vecVboCol) glDeleteBuffers(1, &m_vecVboCol);
        if (m_vecVboQuad) glDeleteBuffers(1, &m_vecVboQuad);
        if (m_vecVboWidth) glDeleteBuffers(1, &m_vecVboWidth);
        if (m_vecVboDepth) glDeleteBuffers(1, &m_vecVboDepth);
        if (m_vecVboClip) glDeleteBuffers(1, &m_vecVboClip);
        m_vecVao = 0; m_vecVboPos = 0; m_vecVboCol = 0; m_vecVboQuad = 0; m_vecVboWidth = 0; m_vecVboDepth = 0; m_vecVboClip = 0;
        if (glx && m_fillVao) glx->glDeleteVertexArrays(1, &m_fillVao);
        if (m_fillVboPos) glDeleteBuffers(1, &m_fillVboPos);
        if (m_fillVboCol) glDeleteBuffers(1, &m_fillVboCol);
        if (m_fillVboDepth) glDeleteBuffers(1, &m_fillVboDepth);
        if (m_fillVboClip) glDeleteBuffers(1, &m_fillVboClip);
        m_fillVao = 0; m_fillVboPos = 0; m_fillVboCol = 0; m_fillVboDepth = 0; m_fillVboClip = 0;
        for (GLuint t : m_tileTexText) if (t) glDeleteTextures(1, &t);
        for (GLuint t : m_tileTexImg) if (t) glDeleteTextures(1, &t);
        m_tileTexText.clear();
        m_tileTexImg.clear();
        doneCurrent();
    }
    // Duong cache .torvec: lop vector san sang TRUOC khi co bat ky `pageReady` nao (R2 da
    // chan raster). `m_loading` chi duoc go trong setPage() tu duong pageReady, nen neu khong
    // go o day thi paintGL ve de "trang trang dang tai" len — MAN HINH TRANG (da do 2026-08-19).
    // Chi go khi lop DAY DU va DUNG trang hien tai: luc do overlay chac chan ve ra noi dung
    // that, khong pha luat "luon hien ra thu gi do ngay" (§2.1).
    if (m_vecLayer && m_vecLayer->isReady() && m_vecLayer->isComplete()
        && m_vecLayer->pageIndex() == m_pageIndex && !m_pageSizePt.isEmpty()) {
        m_loading = false;
    }
    update();
}

void PdfGpuView::setForeignAnnotLayer(std::shared_ptr<ForeignAnnotLayer> layer) {
    m_fgnLayer = layer;
    m_fgnRegPage = -1;
    m_fgnRegImg  = {};
    qDebug().noquote() << "[fgnlayer] set page=" << (layer ? layer->pageIndex() : -1)
                       << "ready=" << (layer && layer->isReady());
    update();
}

void PdfGpuView::setForeignAnnotRegion(int page, double scale, QRect regionPx, const QImage& img) {
    if (img.isNull()) return;
    if (page != m_pageIndex) return;
    if (qAbs(scale - m_zoom) > 1e-6) return;
    m_fgnRegPage  = page;
    m_fgnRegScale = scale;
    m_fgnRegRect  = regionPx;
    m_fgnRegImg   = img;
    update();
}

// 🔴🔴 BAT BIEN 2026-09-01 — "NEN VECTOR KHONG DUOC NUOT MARKUP".
// Lop vector dung tu NOI DUNG TRANG; annotation KHONG nam trong do. Khi overlay ve duoc
// het markup (overlayCapable) thi khong sao. Nhung khi overlayCapable=false, thiet ke cu
// trong cay vao ANH RASTER de ve markup (`pagesNeedGenerate`) — ma o nen vector thi
// KHONG CO raster nao ca ⇒ markup BIEN MAT. Lop vector dung xong luc nao thi mat luc do,
// va zoom chinh la thu kich hoat dung vector ⇒ trieu chung "mat markup khi zoom" o CA
// Single lan Continuous. ⇒ Trang nao chua an toan thi O LAI voi raster.
void PdfGpuView::setVectorAnnotSafe(int page, bool safe) {
    const bool old = m_vecAnnotSafe.value(page, true);
    if (old == safe) return;
    m_vecAnnotSafe[page] = safe;
    qDebug().noquote() << "[vector] trang" << page << (safe ? "AN TOAN" : "KHONG an toan")
                       << "cho nen vector (markup)";
    update();
}

// W1 (01/09): "Co tai lieu dang mo" — tra loi tu CON TRO TAI LIEU, khong phai anh.
// Moi PdfGpuView cua tab tai lieu duoc MainWindow setLinksDocument() luc tao,
// va bi delete truoc khi doc bi huy ⇒ con tro song suot vong doi view.
bool PdfGpuView::hasDocument() const {
    return m_linksDoc && m_linksDoc->isOpen();
}

bool PdfGpuView::shouldUseVectorOverlay() const {
    const double onScreenW = m_pageSizePt.width() * m_zoom;
    // CUNG MOT LUAT voi ContinuousView::rasterOnlyApplies: nen vector duoc dung khi
    // overlay ve duoc het markup (m_vecAnnotSafe) HOAC lop comment da san sang cho trang
    // nay (no ve chu thich de len nen vector). Chua san sang => tam raster, ve lai khi xong.
    const bool commentReady = m_fgnLayer && m_fgnLayer->isReady()
        && m_fgnLayer->pageIndex() == m_pageIndex && !m_fgnLayer->image().isNull();
    bool result = m_vecLayer && m_vecLayer->isReady()
        && m_vecLayer->isComplete()
        && m_vecLayer->pageIndex() == m_pageIndex
        && (m_vecAnnotSafe.value(m_pageIndex, true) || commentReady);   // xem setVectorAnnotSafe
    if (result != m_vecLastOverlayState) {
        m_vecLastOverlayState = result;
        qDebug().noquote() << "[vector] overlay" << (result ? "ON" : "OFF")
                           << "zoom=" << m_zoom
                           << "page=" << m_pageIndex
                           << "onScreenW=" << onScreenW
                           << "texW=" << m_texW;
    }
    return result;
}

// R3 (SPEC_PERF_HEAVYPAGE): thumbnail trang nang dung PDFium ton 5.355 ms (do 2026-08-19,
// trang 2,54 trieu path) vi PDFium phai duyet het tung path du anh ra be bang con tem.
// Lop vector DA nam san trong VBO tren GPU — ve lai no o co thumbnail chi ton vai chuc ms.
QImage PdfGpuView::renderVectorThumbnail(double scale) {
    if (!m_vecLayer || !m_vecLayer->isReady() || !m_vecLayer->isComplete()) return QImage();
    if (m_vecLayer->pageIndex() != m_pageIndex) return QImage();
    if (m_pageSizePt.width() <= 0 || m_pageSizePt.height() <= 0 || scale <= 0.0) return QImage();
    if (!isValid() || !context()) {
        qDebug().noquote() << "[thumb] renderVectorThumbnail: KHONG co GL context — bo qua";
        return QImage();
    }

    const int tw = qMax(1, int(m_pageSizePt.width()  * scale));
    const int th = qMax(1, int(m_pageSizePt.height() * scale));
    // 🔴 SIEU LAY MAU x3: o ty le 0,15 net ve mong hon 1 pixel nen mo han di — do duoc
    //    muc chi con 30,6% so voi 45,5% cua ban PDFium (2026-08-19). Ve lon gap 3 roi thu
    //    nho MUOT giu lai net manh, giong cach PDFium ep toi thieu 1 px.
    constexpr int kSS = 3;
    const int rw = tw * kSS, rh = th * kSS;
    QElapsedTimer _t; _t.start();

    QImage out;
    makeCurrent();
    if (!QOpenGLContext::currentContext()) {
        doneCurrent();
        qDebug().noquote() << "[thumb] renderVectorThumbnail: makeCurrent KHONG co context — bo qua";
        return QImage();
    }
    {
        QOpenGLFramebufferObjectFormat fmt;
        // Lop vector dung DEPTH de xep thu tu ve — thieu depth la sai thu tu chong lop.
        fmt.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        QOpenGLFramebufferObject fbo(rw, rh, fmt);
        if (fbo.bind()) {
            GLint prevVp[4] = {0, 0, 0, 0};
            glGetIntegerv(GL_VIEWPORT, prevVp);
            glViewport(0, 0, rw, rh);
            glClearColor(1.f, 1.f, 1.f, 1.f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            // dpr = 1: FBO khong co he so man hinh net cao.
            // Net CAD ~0,25pt o ty le thumbnail cho wRaw ~0,04 => shader ve o 15% do duc
            // (san mac dinh) nen anh nhat trang. PDFium ve hairline DAC 1px. Nang san len
            // cho lan ve nay de thumbnail ro nhu ban PDFium (do 2026-08-19: muc 30,6% vs 45,5%).
            const float _covSave = m_vecCovFloor;
            m_vecCovFloor = 0.90f;
            m_tileNoBudget = true;   // anh xuat phai co du tile
            drawVectorContent(rw, rh, scale * kSS, QPointF(0.0, 0.0), 1.0);
            m_tileNoBudget = false;
            m_vecCovFloor = _covSave;
            fbo.release();
            glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);
            out = fbo.toImage().scaled(tw, th, Qt::IgnoreAspectRatio,
                                       Qt::SmoothTransformation);
        }
    }
    doneCurrent();
    qDebug().noquote() << "[vecthumb] page=" << m_pageIndex
                       << "size=" << tw << "x" << th
                       << "ms=" << _t.elapsed()
                       << "null=" << out.isNull();
    return out;
}

void PdfGpuView::drawVectorOverlay() {
    // 🔴 02/09 — GOC "Single mat 66% net manh": Continuous ve trang do bang RASTER PDFium
    //    (render 4960px roi ha xuong ~957px ⇒ net 0,1px giu duoc coverage that), con Single
    //    ve lop vector 1:1 ⇒ shader ep moi net <1px thanh 1px dac, pixel lang gieng trang
    //    hon. Cung geometry (165.792 segs ca hai duong), cung shader, cung covFloor 0.85.
    //    Fix: cho lop vector sieu lay mau dung nhu cach raster lam — ve vao FBO lon hon kSS
    //    lan roi blit LINEAR xuong. renderVectorThumbnail (2073) da dung kieu nay tu 19/08.
    //    TORREADER_VEC_SS=1 = ve 1:1 nhu cu. Tu ha ss khi FBO vuong qua 20 Mpx.
    static const int kEnvSS = qEnvironmentVariableIntValue("TORREADER_VEC_SS");
    constexpr qint64 kMaxPx = 20000000;
    const double pw = m_pageSizePt.width()  * m_zoom;
    const double ph = m_pageSizePt.height() * m_zoom;
    const qreal  dpr = devicePixelRatioF();
    int ss = kEnvSS > 0 ? kEnvSS : 3;
    QSize fboSz;
    while (ss > 1) {
        const QSize c(int(std::ceil(pw * dpr * ss)), int(std::ceil(ph * dpr * ss)));
        if (c.width() > 0 && c.height() > 0 && qint64(c.width()) * c.height() <= kMaxPx) { fboSz = c; break; }
        --ss;
    }
    const bool viewportOnly = ss < 2 || fboSz.isEmpty();
    const QPointF renderOrigin = viewportOnly ? pageOrigin() : QPointF();
    // DE 24/12 06h45 muc 2 (chan doan): TORREADER_STROKE_TRACE=1 ghi duong ve net cua lop vector moi khung,
    // de doi chieu voi anh PDFium khi do do dam. Chi ghi so, khong doi hanh vi.
    static const bool kStrokeTrace = !qEnvironmentVariableIsEmpty("TORREADER_STROKE_TRACE");
    if (kStrokeTrace)
        qInfo().noquote() << "[stroke-trace] path=" << (viewportOnly ? "direct" : "ss") << "ss=" << ss
                          << "zoom=" << m_zoom << "covFloor=" << m_vecCovFloor << "page=" << m_pageIndex
                          << "segs=" << m_vecLayer->widths().size() << "tileProg=" << (m_tileProg != nullptr);
    if (!m_tileProg || !m_tileVao || !context()) {
        drawVectorContent(width(), height(), m_zoom, pageOrigin(), dpr);
        return;
    }

    GLint prevVp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, prevVp);
    if (viewportOnly) fboSz = QSize(prevVp[2], prevVp[3]);
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    if (!m_ssFbo || m_ssFboSize != fboSz) {
        QElapsedTimer _fbT; _fbT.start();
        delete m_ssFbo;
        QOpenGLFramebufferObjectFormat fmt;
        fmt.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        m_ssFbo = new QOpenGLFramebufferObject(fboSz, fmt);
        m_ssFboSize = fboSz;
        m_ssLayerUid = 0;
        qDebug().noquote() << "[paintms] cap phat FBO lay mau ms=" << _fbT.elapsed() << "size=" << fboSz.width() << "x" << fboSz.height();
    }
    if (!m_ssFbo->isValid()) {
        drawVectorContent(width(), height(), m_zoom, pageOrigin(), dpr);
        return;
    }

    static const bool kPaintFin = !qEnvironmentVariableIsEmpty("TORREADER_PAINTMS");   // chi de DO: glFinish giua cac pha
    QElapsedTimer _phT; _phT.start();
    auto phase = [&](const char* nm) {
        if (!kPaintFin) return;
        glFinish();
        const qint64 ms = _phT.restart();
        if (ms >= 15) qDebug().noquote() << "[paintms] pha" << nm << "ms=" << ms << "page=" << m_pageIndex;
    };
    const QPointF dragOffset = m_draggingAnnot ? m_dragNoteOffsetPt : QPointF();
    const QRectF dragRect = m_draggingAnnot ? m_dragNoteRect : QRectF();
    const bool changed = m_ssLayerUid != m_vecLayer->uid()
        || m_ssTilesGeneration != m_vecLayer->tilesGeneration()
        || m_ssZoom != m_zoom * ss || m_ssDpr != dpr
        || m_ssOrigin != renderOrigin
        || m_ssDragNoteOffset != dragOffset || m_ssDragNoteRect != dragRect;
    if (changed || m_ssNextStroke < m_vecLayer->widths().size() || m_tilePending) {
        m_ssFbo->bind();
        glViewport(0, 0, fboSz.width(), fboSz.height());
        if (changed) {
            glDisable(GL_SCISSOR_TEST);
            glDepthMask(GL_TRUE);
            glClearColor(1.f, 1.f, 1.f, 1.f);
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            if (viewportOnly) {
                // Preserve QPainter's subpixel paper edge before adding the native vector pixels.
                auto* glx = context()->extraFunctions();
                glx->glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(prevFbo));
                glx->glBlitFramebuffer(0, 0, fboSz.width(), fboSz.height(),
                                      0, 0, fboSz.width(), fboSz.height(), GL_COLOR_BUFFER_BIT, GL_NEAREST);
                glx->glBindFramebuffer(GL_FRAMEBUFFER, m_ssFbo->handle());
            }
            m_ssNextStroke = -1;
            m_ssNextImage = m_ssNextText = 0;
            m_ssLayerUid = m_vecLayer->uid();
            m_ssTilesGeneration = m_vecLayer->tilesGeneration();
            m_ssZoom = m_zoom * ss;
            m_ssDpr = dpr;
            m_ssOrigin = renderOrigin;
            m_ssDragNoteOffset = dragOffset;
            m_ssDragNoteRect = dragRect;
        }
        QElapsedTimer budget;
        budget.start();
        drawVectorContent(viewportOnly ? width() : int(std::round(double(fboSz.width()) / dpr)),
                          viewportOnly ? height() : int(std::round(double(fboSz.height()) / dpr)),
                          m_zoom * ss, renderOrigin, dpr, &m_ssNextStroke);
        phase("ve-vector-vao-FBO(tong)");
        m_ssFbo->release();
        if (m_ssNextStroke < m_vecLayer->widths().size() || m_tilePending)
            QTimer::singleShot(16, this, [this] { update(); });
        else
            qDebug().noquote() << "[vector] SSAA ready page=" << m_pageIndex
                               << "size=" << fboSz << "lastSliceMs=" << budget.elapsed();
    }
    glViewport(prevVp[0], prevVp[1], prevVp[2], prevVp[3]);

    const QPointF orig = pageOrigin();
    const QRectF output = viewportOnly ? QRectF(rect()) : QRectF(orig, QSizeF(pw, ph));
    GLboolean blendWasOn = glIsEnabled(GL_BLEND);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    m_tileProg->bind();
    QMatrix4x4 m;
    m.ortho(0.f, float(width()), float(height()), 0.f, -1.f, 1.f);
    glUniformMatrix4fv(m_tileMvpLoc, 1, GL_FALSE, m.constData());
    for (int i = 0; i < 64; ++i)
        m_tileProg->setUniformValue(QString("uClips[%1]").arg(i).toUtf8().constData(),
                                    QVector4D(0.f, 0.f, 0.f, 0.f));
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_ssFbo->texture());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, viewportOnly ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, viewportOnly ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glUniform1i(m_tileTexLoc, 0);
    glUniform1i(m_tileIsAlphaLoc, 0);
    glUniform4f(m_tileColorLoc, 1.f, 1.f, 1.f, 1.f);
    // Chieu cao AM: hang duoi cung cua FBO la DAY trang, tile shader lay vUV.y = aCorner.y
    // tinh tu canh tren cua uRect → khong bi luoc nguoc anh.
    glUniform4f(m_tileRectLoc, float(output.x()), float(output.bottom()),
                float(output.width()), float(-output.height()));
    glUniform1f(m_tileDepthLoc, 0.f);
    glUniform1f(m_tileClipIdxLoc, 0.f);
    QOpenGLContext* cur = QOpenGLContext::currentContext();
    QOpenGLExtraFunctions* glx = cur ? cur->extraFunctions() : nullptr;
    if (glx) {
        // A viewport-sized FBO keeps native zoom sharp without painting its white margin over the desk.
        if (viewportOnly) {
            glEnable(GL_SCISSOR_TEST);
            glDisable(GL_BLEND); // This image already contains the white paper and its blended strokes.
            glScissor(int(std::floor(orig.x() * dpr)), int(std::floor((height() - orig.y() - ph) * dpr)),
                      int(std::ceil(pw * dpr)), int(std::ceil(ph * dpr)));
        }
        glx->glBindVertexArray(m_tileVao);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        if (viewportOnly) {
            glDisable(GL_SCISSOR_TEST);
            glEnable(GL_BLEND);
        }
        glx->glBindVertexArray(0);
        for (int _i = 0; _i < 8; ++_i) glDisableVertexAttribArray(_i);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    m_tileProg->release();
    if (!blendWasOn) glDisable(GL_BLEND);
    phase("blit-FBO-ra-man");
}

void PdfGpuView::drawVectorContent(int vpW, int vpH, double zoom, QPointF orig, qreal dprIn,
                                   int* nextStroke) {
    if (!m_vecLayer || !m_vecLayer->isReady()) return;
    if (m_vecLayer->widths().isEmpty() && m_vecLayer->fillVerts().isEmpty()) return;
    QOpenGLContext* cur = QOpenGLContext::currentContext();
    QOpenGLExtraFunctions* glx = cur ? cur->extraFunctions() : nullptr;
    if (!glx) return;

    // 2026-08-24: TAM thoi quay ve duong ve CU lam mac dinh — duong gop lam VANG app tren
    // trang 15,9 trieu dinh cua Combine.pdf (VectorGpuRenderer giu toi 6 lop trong m_bufs,
    // moi lop ~200 MB bo dem GPU => het bo nho => crash trong Qt6Gui.dll).
    // Bat lai bang TORREADER_VEC_UNIFIED=1 sau khi da chan bo dem theo BYTE.
    static const bool kUnified = !qEnvironmentVariableIsEmpty("TORREADER_VEC_UNIFIED");
    // Thumbnail exports need the complete image in one call.
    if (kUnified && !nextStroke && !m_tileNoBudget) {
        if (!m_vgrUnifiedInit) { m_vgrUnified.initialize(); m_vgrUnifiedInit = true; }
        const QMatrix4x4 mvpU = vectorTransform(vpW, vpH, zoom, orig);
        const QSizeF vpU = m_vecLayer->pageSizePt();
        const double vpRefU = (m_vecLayer->rotation() & 1) ? vpU.height() : vpU.width();
        const float pxPerPtU = (vpRefU > 0.0)
            ? float(m_pageSizePt.width() * zoom / vpRefU) : float(zoom);
        m_vgrUnified.setCovFloor(m_vecCovFloor);
        m_vgrUnified.draw(*m_vecLayer, mvpU, QSize(vpW, vpH), pxPerPtU);
        if (m_vgrUnified.takePendingUploads()) QMetaObject::invokeMethod(this, "update", Qt::QueuedConnection);
        return;
    }

    // Upload VBOs once per page
    QElapsedTimer _upT; _upT.start();
    const bool _willUpload = (m_vecUploadedPage != m_vecLayer->pageIndex());
    if (_willUpload) {
        if (m_vecVao) { glx->glDeleteVertexArrays(1, &m_vecVao); m_vecVao = 0; }
        if (m_vecVboPos) { glDeleteBuffers(1, &m_vecVboPos); m_vecVboPos = 0; }
        if (m_vecVboCol) { glDeleteBuffers(1, &m_vecVboCol); m_vecVboCol = 0; }
        if (m_vecVboQuad) { glDeleteBuffers(1, &m_vecVboQuad); m_vecVboQuad = 0; }
        if (m_vecVboWidth) { glDeleteBuffers(1, &m_vecVboWidth); m_vecVboWidth = 0; }
        if (m_vecVboDepth) { glDeleteBuffers(1, &m_vecVboDepth); m_vecVboDepth = 0; }
        if (m_vecVboClip) { glDeleteBuffers(1, &m_vecVboClip); m_vecVboClip = 0; }
        if (m_fillVao) { glx->glDeleteVertexArrays(1, &m_fillVao); m_fillVao = 0; }
        if (m_fillVboPos) { glDeleteBuffers(1, &m_fillVboPos); m_fillVboPos = 0; }
        if (m_fillVboCol) { glDeleteBuffers(1, &m_fillVboCol); m_fillVboCol = 0; }
        if (m_fillVboDepth) { glDeleteBuffers(1, &m_fillVboDepth); m_fillVboDepth = 0; }
        if (m_fillVboClip) { glDeleteBuffers(1, &m_fillVboClip); m_fillVboClip = 0; }

        // -- Fill VBOs --
        if (!m_vecLayer->fillVerts().isEmpty()) {
            glx->glGenVertexArrays(1, &m_fillVao);
            glx->glBindVertexArray(m_fillVao);

            glGenBuffers(1, &m_fillVboPos);
            glBindBuffer(GL_ARRAY_BUFFER, m_fillVboPos);
            glBufferData(GL_ARRAY_BUFFER, m_vecLayer->fillVerts().size() * sizeof(float),
                         m_vecLayer->fillVerts().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

            glGenBuffers(1, &m_fillVboCol);
            glBindBuffer(GL_ARRAY_BUFFER, m_fillVboCol);
            glBufferData(GL_ARRAY_BUFFER, m_vecLayer->fillColors().size() * sizeof(uint8_t),
                         m_vecLayer->fillColors().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4 * sizeof(uint8_t), nullptr);

            glGenBuffers(1, &m_fillVboDepth);
            glBindBuffer(GL_ARRAY_BUFFER, m_fillVboDepth);
            glBufferData(GL_ARRAY_BUFFER, m_vecLayer->fillDepths().size() * sizeof(float),
                         m_vecLayer->fillDepths().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);

            if (!m_vecLayer->fillClipIdx().isEmpty()) {
                glGenBuffers(1, &m_fillVboClip);
                glBindBuffer(GL_ARRAY_BUFFER, m_fillVboClip);
                glBufferData(GL_ARRAY_BUFFER, m_vecLayer->fillClipIdx().size() * sizeof(float),
                             m_vecLayer->fillClipIdx().constData(), GL_STATIC_DRAW);
                glEnableVertexAttribArray(3);
                glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
            }

            glx->glBindVertexArray(0);
        }

        // -- Stroke VBOs --
        if (!m_vecLayer->widths().isEmpty()) {
            glx->glGenVertexArrays(1, &m_vecVao);
            glx->glBindVertexArray(m_vecVao);

            static const float quadVerts[8] = { 0,0, 0,1, 1,0, 1,1 };
            glGenBuffers(1, &m_vecVboQuad);
            glBindBuffer(GL_ARRAY_BUFFER, m_vecVboQuad);
            glBufferData(GL_ARRAY_BUFFER, sizeof(quadVerts), quadVerts, GL_STATIC_DRAW);
            glEnableVertexAttribArray(0);
            glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
            glx->glVertexAttribDivisor(0, 0);

            glGenBuffers(1, &m_vecVboPos);
            glBindBuffer(GL_ARRAY_BUFFER, m_vecVboPos);
            glBufferData(GL_ARRAY_BUFFER, m_vecLayer->verts().size() * sizeof(float),
                         m_vecLayer->verts().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(1);
            glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
            glx->glVertexAttribDivisor(1, 1);
            glEnableVertexAttribArray(2);
            glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                                  reinterpret_cast<void*>(2 * sizeof(float)));
            glx->glVertexAttribDivisor(2, 1);

            glGenBuffers(1, &m_vecVboCol);
            glBindBuffer(GL_ARRAY_BUFFER, m_vecVboCol);
            glBufferData(GL_ARRAY_BUFFER, m_vecLayer->colors().size() * sizeof(uint8_t),
                         m_vecLayer->colors().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(3);
            glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4 * sizeof(uint8_t), nullptr);
            glx->glVertexAttribDivisor(3, 1);

            glGenBuffers(1, &m_vecVboWidth);
            glBindBuffer(GL_ARRAY_BUFFER, m_vecVboWidth);
            glBufferData(GL_ARRAY_BUFFER, m_vecLayer->widths().size() * sizeof(float),
                         m_vecLayer->widths().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(4);
            glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
            glx->glVertexAttribDivisor(4, 1);

            glGenBuffers(1, &m_vecVboDepth);
            glBindBuffer(GL_ARRAY_BUFFER, m_vecVboDepth);
            glBufferData(GL_ARRAY_BUFFER, m_vecLayer->depths().size() * sizeof(float),
                         m_vecLayer->depths().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(5);
            glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
            glx->glVertexAttribDivisor(5, 1);

            if (!m_vecLayer->clipIdx().isEmpty()) {
                glGenBuffers(1, &m_vecVboClip);
                glBindBuffer(GL_ARRAY_BUFFER, m_vecVboClip);
                glBufferData(GL_ARRAY_BUFFER, m_vecLayer->clipIdx().size() * sizeof(float),
                             m_vecLayer->clipIdx().constData(), GL_STATIC_DRAW);
                glEnableVertexAttribArray(6);
                glVertexAttribPointer(6, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
                glx->glVertexAttribDivisor(6, 1);
            }

            glx->glBindVertexArray(0);
        }

        m_vecUploadedPage = m_vecLayer->pageIndex();
        qDebug().noquote() << "[paintms] upload VBO ms=" << _upT.elapsed() << "page=" << m_vecUploadedPage;
    }
    static const bool kPaintFin2 = !qEnvironmentVariableIsEmpty("TORREADER_PAINTMS");
    if (kPaintFin2 && _willUpload) { glFinish(); qDebug().noquote() << "[paintms] upload VBO + glFinish ms=" << _upT.elapsed(); }

    GLboolean blendWasOn = glIsEnabled(GL_BLEND);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    const bool firstSlice = !nextStroke || *nextStroke < 0;
    if (firstSlice) glClear(GL_DEPTH_BUFFER_BIT);

    const QPointF pgOrig = orig;
    const double  pgW = m_pageSizePt.width()  * zoom;
    const double  pgH = m_pageSizePt.height() * zoom;
    const qreal   dpr = dprIn;
    const int sx = int(std::floor(pgOrig.x() * dpr));
    const int sy = int(std::floor((vpH - (pgOrig.y() + pgH)) * dpr));
    const int sw = int(std::ceil(pgW * dpr));
    const int sh = int(std::ceil(pgH * dpr));
    GLint prevScissor[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_SCISSOR_BOX, prevScissor);
    const GLboolean prevScissorOn = glIsEnabled(GL_SCISSOR_TEST);
    glEnable(GL_SCISSOR_TEST);
    glScissor(sx, sy, qMax(0, sw), qMax(0, sh));

    QMatrix4x4 mvp = vectorTransform(vpW, vpH, zoom, orig);

    auto uploadClips = [&](QOpenGLShaderProgram* prog) {
        if (!prog) return;
        const QVector<QRectF>& cl = m_vecLayer->clips();
        // T13 (GOP 18/12 muc 2): 1 lan tra vi tri mang + 1 lenh tai ca 64 phan tu (thay 64 lan tra ten + QString).
        QVector4D arr[64];
        for (int i = 0; i < 64; ++i) {
            const QRectF r = (i < cl.size()) ? cl[i] : QRectF();
            arr[i] = QVector4D(float(r.x()), float(r.y()), float(r.width()), float(r.height()));
        }
        const int loc = prog->uniformLocation("uClips[0]");
        if (loc >= 0) prog->setUniformValueArray(loc, arr, 64);
    };

    QElapsedTimer _dcT; _dcT.start();
    auto dcMark = [&](const char* nm) {
        if (!kPaintFin2) return;
        glFinish();
        const qint64 ms = _dcT.restart();
        if (ms >= 10) qDebug().noquote() << "[paintms] pha" << nm << "ms=" << ms << "page=" << m_pageIndex;
    };
    // -- Draw fills BEFORE strokes --
    if (firstSlice && m_fillProg && m_fillVao && !m_vecLayer->fillVerts().isEmpty()) {
        m_fillProg->bind();
        m_fillProg->setUniformValue(m_fillMvpLoc, mvp);
        uploadClips(m_fillProg);
        glx->glBindVertexArray(m_fillVao);
        const int _opaqueVerts = m_vecLayer->fillOpaqueFloats() / 2;
        if (_opaqueVerts > 0) glDrawArrays(GL_TRIANGLES, 0, _opaqueVerts);
        glx->glBindVertexArray(0);
        m_fillProg->release();
        dcMark("ve-fill");
    }

    if (nextStroke && firstSlice) *nextStroke = 0;
    // -- Draw strokes --
    if (m_vecProg && m_vecVao && !m_vecLayer->widths().isEmpty()) {
        m_vecProg->bind();
        m_vecProg->setUniformValue(m_vecMvpLoc, mvp);
        uploadClips(m_vecProg);
        const QSizeF vp = m_vecLayer->pageSizePt();
        const double vpRef = (m_vecLayer->rotation() & 1) ? vp.height() : vp.width();
        const float pxPerPt = (vpRef > 0.0)
            ? float(m_pageSizePt.width() * zoom / vpRef) : float(zoom);
        glUniform2f(m_vecViewportLoc, float(vpW), float(vpH));
        glUniform1f(m_vecPxPerPtLoc, pxPerPt);
        glUniform1f(m_vecCovFloorLoc, m_vecCovFloor);

        glx->glBindVertexArray(m_vecVao);
        const int strokes = m_vecLayer->widths().size();
        if (nextStroke) {
            auto offset = [&](int index) {
                glBindBuffer(GL_ARRAY_BUFFER, m_vecVboPos);
                glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                                      reinterpret_cast<void*>(quintptr(index) * 4 * sizeof(float)));
                glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                                      reinterpret_cast<void*>((quintptr(index) * 4 + 2) * sizeof(float)));
                glBindBuffer(GL_ARRAY_BUFFER, m_vecVboCol);
                glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4,
                                      reinterpret_cast<void*>(quintptr(index) * 4));
                const GLuint buffers[] = {m_vecVboWidth, m_vecVboDepth, m_vecVboClip};
                for (int i = 0; i < 3; ++i) {
                    if (!buffers[i]) continue;
                    glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
                    glVertexAttribPointer(4 + i, 1, GL_FLOAT, GL_FALSE, sizeof(float),
                                          reinterpret_cast<void*>(quintptr(index) * sizeof(float)));
                }
            };
            // Keep draw order/depth and SSAA samples, but include GPU completion in the GUI budget.
            QElapsedTimer slice;
            slice.start();
            int batch = 128;
            const int budgetMs = firstSlice ? 24 : 48; // Leave room for the first frame's FBO and painter setup.
            while (*nextStroke < strokes && slice.elapsed() < budgetMs) {
                offset(*nextStroke);
                const int count = qMin(batch, strokes - *nextStroke);
                const qint64 start = slice.elapsed();
                glx->glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);
                glFinish();
                *nextStroke += count;
                if (slice.elapsed() - start < 2) batch = qMin(batch * 2, 16384);
            }
            offset(0);
        } else {
            glx->glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, strokes);
        }
        glx->glBindVertexArray(0);

        if (!m_vecDrawLogged && (!nextStroke || *nextStroke == strokes)) {
            m_vecDrawLogged = true;
            qDebug().noquote() << "[vector] draw OK page=" << m_vecLayer->pageIndex()
                               << "segs=" << m_vecLayer->widths().size();
        }

        m_vecProg->release();
        dcMark("ve-stroke(instanced)");
    }

    m_tilePending = false;
    const bool geometryDone = !nextStroke || *nextStroke >= m_vecLayer->widths().size();
    auto drawTiles = [&](const QVector<TextTile>& tiles, QVector<GLuint>& texs, int* nextTile) {
        if (tiles.isEmpty()) return;
        const quint32 gen = m_vecLayer->tilesGeneration();
        // 🔴 PHAI kiem ca UID CUA LOP. Hai trang khac nhau co the co CUNG so tile va CUNG
        //    tilesGeneration (deu = 0 khi khong co note) => dieu kien cu cho la "van con dung"
        //    va DUNG LAI texture cua TRANG CU cho tile cua TRANG MOI: anh trang truoc bi keo
        //    vao o cua trang sau => logo ra KHOI VAN NGANG (loi owner bao 2026-08-19).
        //    `VectorLayer::uid()` moi cho tung the hien nen phan biet duoc.
        const quint64 uid = m_vecLayer->uid();
        if (texs.size() != tiles.size() || m_tileTexGen != gen || m_tileTexUid != uid) {
            for (GLuint t : texs) if (t) glDeleteTextures(1, &t);
            texs.fill(0, tiles.size());
        }
        // tt.rectPt nam o khong gian CHUA xoay cua VectorLayer. Nghich dao mvp de lay
        // vung nhin DUNG khong gian do (mvp da gom ca phep /Rotate).
        QMatrix4x4 invMvp = mvp.inverted();
        auto projectNdc = [&](float cx, float cy) -> QPointF {
            QVector4D v = invMvp * QVector4D(cx, cy, 0, 1);
            return (v.w() != 0.f) ? QPointF(v.x() / v.w(), v.y() / v.w()) : QPointF();
        };
        const QRectF visPt = QRectF(projectNdc(-1.f, 1.f), projectNdc(1.f, -1.f)).normalized();
        for (int i = nextTile ? *nextTile : 0; i < tiles.size(); ++i) {
            const TextTile& tt = tiles[i];
            if (!visPt.intersects(tt.rectPt)) {
                if (nextTile) *nextTile = i + 1;
                continue;
            }
            QRectF drawRect = tt.rectPt;
            if (m_draggingAnnot && !m_dragNoteRect.isNull() && tt.isNote && m_dragNoteRect.intersects(tt.rectPt)) {
                drawRect.translate(m_dragNoteOffsetPt);
            }
            if (texs[i] == 0) {
                if (!m_tileNoBudget && m_tileUploaded >= 8 && m_tileClock.elapsed() >= 12) {
                    m_tilePending = true;   // het ngan sach khung: tile nay hien o khung ke tiep
                    if (nextTile) break;
                    continue;
                }
                ++m_tileUploaded;
                glGenTextures(1, &texs[i]);
                glBindTexture(GL_TEXTURE_2D, texs[i]);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                if (tt.isAlpha) {
                    const QImage& src = tt.img;
                    glPixelStorei(GL_UNPACK_ROW_LENGTH, src.bytesPerLine());
                    g_gpuTexBytes.fetchAndAddOrdered(qint64(src.width()) * src.height()); g_gpuTexAlive.fetchAndAddOrdered(1);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, src.width(), src.height(), 0,
                                 GL_RED, GL_UNSIGNED_BYTE, src.constBits());
                    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                } else {
                    QImage src = tt.img.convertToFormat(QImage::Format_RGBA8888);
                    g_gpuTexBytes.fetchAndAddOrdered(qint64(src.width()) * src.height() * 4); g_gpuTexAlive.fetchAndAddOrdered(1);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, src.width(), src.height(), 0,
                                 GL_RGBA, GL_UNSIGNED_BYTE, src.constBits());
                }
                // 🔴 CHI sinh mipmap cho tile CHU (anh mot kenh alpha). Tile ANH la RGBA
                //    KHONG nhan san alpha: diem trong suot co RGB = den, mipmap tron chung
                //    vao diem nhin thay => thu nho la ca logo NGA DEN (do that 2026-08-19:
                //    logo CC1/CONINCO ra khoi den o zoom 42%). Anh khong mipmap chi hoi ram
                //    rang cua khi thu rat nho — doi lai mau DUNG.
                if (tt.isAlpha) {
                    glGenerateMipmap(GL_TEXTURE_2D);
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                } else {
                    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
                }
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            }
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, texs[i]);
            m_tileProg->setUniformValue(m_tileTexLoc, 0);
            glUniform1i(m_tileIsAlphaLoc, tt.isAlpha ? 1 : 0);
            glUniform4f(m_tileColorLoc, qRed(tt.color)/255.0f, qGreen(tt.color)/255.0f,
                        qBlue(tt.color)/255.0f, 1.0f);
            glUniform4f(m_tileRectLoc, float(drawRect.x()), float(drawRect.y()),
                        float(drawRect.width()), float(drawRect.height()));
            glUniform1f(m_tileDepthLoc, tt.depth);
            glUniform1f(m_tileClipIdxLoc, tt.clipIdx);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            if (nextTile) *nextTile = i + 1;
        }
    };
    // ponytail: tiles (images + text) are semi-transparent composites that must
    // NOT write depth — a 34%-opaque image tile writing depth would reject later
    // text tiles via depth test even though the text should show through the gaps.
    glDepthMask(GL_FALSE);

    if (geometryDone && m_tileProg && m_tileVao) {
        m_tileProg->bind();
        glUniformMatrix4fv(m_tileMvpLoc, 1, GL_FALSE, mvp.constData());
        uploadClips(m_tileProg);
        glx->glBindVertexArray(m_tileVao);
        m_tileUploaded = 0; m_tilePending = false; m_tileClock.start();
        drawTiles(m_vecLayer->imageTiles(), m_tileTexImg, nextStroke ? &m_ssNextImage : nullptr);
        if (!nextStroke || !m_tilePending)
            drawTiles(m_vecLayer->textTiles(), m_tileTexText, nextStroke ? &m_ssNextText : nullptr);
        m_tileTexGen = m_vecLayer->tilesGeneration();
        m_tileTexUid = m_vecLayer->uid();
        if (m_tilePending) QMetaObject::invokeMethod(this, "update", Qt::QueuedConnection);
        glx->glBindVertexArray(0);
        m_tileProg->release();
        dcMark("ve-tiles");
    }

    // Mang to ban trong suot: ve SAU CUNG (dung thu tu tai lieu vi chung la object cuoi),
    // depth test VAN bat de khong de len thu o TREN, nhung KHONG ghi depth —
    // neu ghi thi no xoa sach net phia sau thay vi cho hien xuyen qua.
    {
        const int _allVerts = m_vecLayer->fillVerts().size() / 2;
        const int _opaqueVerts = m_vecLayer->fillOpaqueFloats() / 2;
        const int _alphaVerts = _allVerts - _opaqueVerts;
        if (geometryDone && (!nextStroke || !m_tilePending)
            && _alphaVerts > 0 && m_fillProg && m_fillVao) {
            glDepthMask(GL_FALSE);
            m_fillProg->bind();
            m_fillProg->setUniformValue(m_fillMvpLoc, mvp);
            uploadClips(m_fillProg);
            glx->glBindVertexArray(m_fillVao);
            glDrawArrays(GL_TRIANGLES, _opaqueVerts, _alphaVerts);
            glx->glBindVertexArray(0);
            m_fillProg->release();
        }
    }

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);

    if (prevScissorOn) glScissor(prevScissor[0], prevScissor[1], prevScissor[2], prevScissor[3]);
    else               glDisable(GL_SCISSOR_TEST);

    if (!blendWasOn) glDisable(GL_BLEND);

    // Tra SACH trang thai GL truoc khi nha lai cho QPainter.
    glx->glBindVertexArray(0);
    for (int _i = 0; _i < 8; ++_i) glDisableVertexAttribArray(_i);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, 0);
    glUseProgram(0);
    // 🔴🔴 0903 — GOC "chu bi soc cheo tren trang nen VECTOR" (owner bao 03/09).
    // Khoi don cu tra VAO/attrib/buffer/texture/program NHUNG BO SOT cac CO TRANG THAI.
    // Nguy nhat la GL_DEPTH_TEST: QPainter mo lai ve chu bang cac o texture (dem glyph);
    // neu depth test con bat, manh chu bi SO DO SAU voi hinh hoc cua lop vector va bi
    // LOAI BO theo dung hinh dang net ve ben duoi => chu thung thanh soc cheo, con chu
    // nam cho trong thi ve dac. Do duoc: cung chuoi do tren trang nen RASTER ve SACH.
    // Hinh khoi (line/rect) khong lo vi chung la hinh hoc don gian, khong dung texture.
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDepthMask(GL_TRUE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);   // mac dinh Qt (mau nhan san alpha)
}

// ── paintGL sub-helpers (extracted from paintGL) ───────────────────────────

QColor PdfGpuView::deskBgColor() const {
    return m_darkMode ? QColor(QString::fromLatin1(darkHC().deskBg)) : QColor(QString::fromLatin1(lightHC().deskBg));
}

void PdfGpuView::drawPageBase(bool pureVector) {
    // QPainter clips may leave stencil testing enabled; the PDF base must not inherit it.
    glDisable(GL_STENCIL_TEST);
    if (m_textureDirty && !m_pendingImage.isNull()) {
        uploadTexture(m_pendingImage);
        m_pendingImage  = {};
        m_textureDirty  = false;
    }

    QColor bg = deskBgColor();
    glClearColor((float)bg.redF(), (float)bg.greenF(), (float)bg.blueF(), 1.f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (m_hasImage && m_texture && !m_pageSizePt.isEmpty() && !pureVector) {
        m_program->bind();
        QMatrix4x4 transform = computeTransform();
        glUniformMatrix4fv(m_uTransform, 1, GL_FALSE, transform.constData());
        glUniform1i(m_uHasTex, 1);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, m_texture);
        {
            QOpenGLVertexArrayObject::Binder binder(&m_vao);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        m_program->release();
    } else if (pureVector && !m_pageSizePt.isEmpty()) {
        m_program->bind();
        QMatrix4x4 transform = computeTransform();
        glUniformMatrix4fv(m_uTransform, 1, GL_FALSE, transform.constData());
        glUniform1i(m_uHasTex, 0);
        glUniform4f(m_uBgColor, 1.0f, 1.0f, 1.0f, 1.0f);
        {
            QOpenGLVertexArrayObject::Binder binder(&m_vao);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        m_program->release();
    }
}

void PdfGpuView::drawSharpRegion(QPainter& p, const QPointF& orig, bool pureVector) {
    if (m_sharpPage == m_pageIndex && qAbs(m_sharpScale - m_zoom) < 1e-6 && !m_sharpImage.isNull() && !pureVector) {
        p.save();
        p.setRenderHint(QPainter::Antialiasing, false);
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.drawImage(QPoint(qRound(orig.x() + m_sharpRegion.x()),
                            qRound(orig.y() + m_sharpRegion.y())), m_sharpImage);
        p.restore();
    }
}

void PdfGpuView::drawForeignAnnotLayers(QPainter& p, const QPointF& orig, double pw, double ph, bool pureVector) {
    {
        static int _fgnSig = -1;
        const bool hasL = (m_fgnLayer != nullptr);
        const bool rdy  = hasL && m_fgnLayer->isReady();
        const bool same = hasL && m_fgnLayer->pageIndex() == m_pageIndex;
        const bool img  = hasL && !m_fgnLayer->image().isNull();
        const int sig = (pureVector?1:0) | (hasL?2:0) | (rdy?4:0) | (same?8:0) | (img?16:0);
        if (sig != _fgnSig) {
            _fgnSig = sig;
            qDebug().noquote() << "[fgndraw] pureVector=" << pureVector
                               << "hasLayer=" << hasL << "ready=" << rdy
                               << "samePage=" << same << "hasImg=" << img
                               << "layerPage=" << (hasL ? m_fgnLayer->pageIndex() : -1)
                               << "viewPage=" << m_pageIndex;
        }
    }
    if (pureVector && m_fgnLayer && m_fgnLayer->isReady()
        && m_fgnLayer->pageIndex() == m_pageIndex && !m_fgnLayer->image().isNull()) {
        p.save();
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);
        p.drawImage(QRectF(orig.x(), orig.y(), pw, ph), m_fgnLayer->image());
        p.restore();
    }

    if (pureVector && m_fgnRegPage == m_pageIndex
        && qAbs(m_fgnRegScale - m_zoom) < 1e-6 && !m_fgnRegImg.isNull()) {
        p.save();
        p.setRenderHint(QPainter::SmoothPixmapTransform, false);
        p.drawImage(QPoint(qRound(orig.x() + m_fgnRegRect.x()),
                            qRound(orig.y() + m_fgnRegRect.y())), m_fgnRegImg);
        p.restore();
    }
}

void PdfGpuView::drawMarkupOverlay(QPainter& p, const QPointF& orig, bool pureVector) {
    // LÁT A 09/02: doc thang kho duy nhat cua tai lieu theo trang hien tai — khong copy,
    // khong con ban chép rieng trong view.
    static const QList<AnnotVisual> kEmptyVisuals;
    const QList<AnnotVisual>* vp = nullptr;
    if (m_visualsSrc) {
        auto it = m_visualsSrc->constFind(m_pageIndex);
        if (it != m_visualsSrc->constEnd()) vp = &it.value();
    }
    const QList<AnnotVisual>& visuals = vp ? *vp : kEmptyVisuals;
    {
        static int _lastLogPage = -1, _lastLogSize = -1;
        if (visuals.isEmpty() && (_lastLogPage != m_pageIndex || _lastLogSize != visuals.size())) {
            _lastLogPage = m_pageIndex;
            _lastLogSize = visuals.size();
            qDebug().noquote() << "[annot] overlay skipped — viewPage=" << m_pageIndex << "n=0";
        }
    }
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    int cntVis = 0, cntSticky = 0, cntDrawn = 0;

    for (const AnnotVisual& av : visuals) {
        if (av.page != m_pageIndex) continue;
        ++cntVis;
        if (av.subtype == FPDF_ANNOT_TEXT) ++cntSticky;
        if (!av.paintByOverlay) continue;
        ++cntDrawn;
        const bool isDragged = m_draggingAnnot && !av.uid.isEmpty() && (av.uid == m_dragUid || m_groupUids.contains(av.uid));
        if (isDragged) { p.save(); p.translate(m_dragPixelDelta); }
        QPointF dOrig = orig + QPointF(av.rect.x() * m_zoom, av.rect.y() * m_zoom);
        QRectF dRect(dOrig, QSizeF(av.rect.width() * m_zoom, av.rect.height() * m_zoom));
        QPen strokePen(av.stroke.isValid() ? av.stroke : QColor(Qt::red), qMax(1.0, av.border * m_zoom));  // bb-ok: mau du lieu/overlay/test
        p.setPen(strokePen);
        p.setBrush(av.fill.isValid() && av.fill.alpha() > 0 ? QBrush(av.fill) : Qt::NoBrush);

        switch (av.subtype) {
            case FPDF_ANNOT_INK: {
                for (const auto& stroke : av.ink) {
                    if (stroke.size() < 2) continue;
                    QPolygonF poly;
                    for (const QPointF& pt : stroke)
                        poly << QPointF(orig.x() + pt.x() * m_zoom, orig.y() + pt.y() * m_zoom);
                    p.setBrush(Qt::NoBrush);
                    p.drawPolyline(poly);
                }
                break;
            }
            case FPDF_ANNOT_SQUARE:
                p.drawRect(dRect);
                break;
            case FPDF_ANNOT_CIRCLE:
                p.drawEllipse(dRect);
                break;
            case FPDF_ANNOT_HIGHLIGHT: {
                if (!av.quads.isEmpty()) {
                    p.setBrush(QColor(255, 255, 0, 90));  // bb-ok: mau du lieu/overlay/test
                    p.setPen(Qt::NoPen);
                    for (const QRectF& qr : av.quads) {
                        QPointF qo(orig.x() + qr.x() * m_zoom, orig.y() + qr.y() * m_zoom);
                        p.drawRect(QRectF(qo, QSizeF(qr.width() * m_zoom, qr.height() * m_zoom)));
                    }
                } else {
                    p.setBrush(QColor(255, 255, 0, 90));  // bb-ok: mau du lieu/overlay/test
                    p.setPen(Qt::NoPen);
                    p.drawRect(dRect);
                }
                break;
            }
            case FPDF_ANNOT_LINE: {
                QPointF lA(orig.x() + av.rect.left() * m_zoom, orig.y() + av.rect.top() * m_zoom);
                QPointF lB(orig.x() + av.rect.right() * m_zoom, orig.y() + av.rect.bottom() * m_zoom);
                p.drawLine(lA, lB);
                break;
            }
            case FPDF_ANNOT_POLYGON: {
                if (!av.ink.isEmpty() && av.ink[0].size() >= 3) {
                    QPolygonF poly;
                    for (const QPointF& pt : av.ink[0])
                        poly << QPointF(orig.x() + pt.x() * m_zoom, orig.y() + pt.y() * m_zoom);
                    p.drawPolygon(poly);
                }
                break;
            }
            case FPDF_ANNOT_FREETEXT: {
                // 3 lớp NỀN→VIỀN→CHỮ. CHU ve qua drawFreeTextOverlay CHUNG voi
                // ContinuousView — cung pixelSize=fontSize*zoom, cung le, cung
                // wrap, khong bao gio cat cuth. Lech la chu nhay khi doi che do.
                p.save();
                if (av.hasFill && av.fill.isValid() && av.fill.alpha() > 0)
                    p.fillRect(dRect, av.fill);
                if (av.border > 0.0f) {
                    p.setPen(QPen(av.stroke.isValid() ? av.stroke : QColor(Qt::black),  // bb-ok: mau du lieu/overlay/test
                                  qMax(1.0, av.border * m_zoom)));
                    p.setBrush(Qt::NoBrush);
                    p.drawRect(dRect);
                }
                p.restore();
                drawFreeTextOverlay(p, dRect, av.text, av.fontSize, m_zoom, av.stroke);
                break;
            }
            case FPDF_ANNOT_STAMP: {
                // Insert Image (SPEC_INSERT_IMAGE_2026-08-30): ve anh goc giu kenh
                // alpha (de trong suot nhu nay khong do nen trang).
                if (!av.image.isNull()) {
                    p.save();
                    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
                    p.drawImage(dRect, av.image);
                    p.restore();
                }
                break;
            }
            default: break;
        }
        if (isDragged) p.restore();
    }
    {
        static int sV = -1, sS = -1, sD = -1;
        static double sZ = -1;
        if (cntVis != sV || cntSticky != sS || cntDrawn != sD || qAbs(m_zoom - sZ) > 1e-9) {
            sV = cntVis; sS = cntSticky; sD = cntDrawn; sZ = m_zoom;
            qDebug().noquote() << "[badge] visualsPage=" << cntVis << "stickyNotes=" << cntSticky << "drawn=" << cntDrawn << "pureVector=" << pureVector << "zoom=" << m_zoom;
        }
    }
    p.restore();
}
