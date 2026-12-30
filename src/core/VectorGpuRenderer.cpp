#include "VectorGpuRenderer.h"
#include <QOpenGLExtraFunctions>
#include <QOpenGLContext>
#include <QDebug>
#include <QRectF>
#include <cmath>

void VectorGpuRenderer::initialize()
{
    initializeOpenGLFunctions();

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
    m_vecProg = new QOpenGLShaderProgram();
    m_vecProg->addShaderFromSourceCode(QOpenGLShader::Vertex, vecVsrc);
    m_vecProg->addShaderFromSourceCode(QOpenGLShader::Fragment, vecFsrc);
    if (!m_vecProg->link()) {
        qDebug() << "[vgr] vector shader link failed:" << m_vecProg->log();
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
    m_fillProg = new QOpenGLShaderProgram();
    m_fillProg->addShaderFromSourceCode(QOpenGLShader::Vertex, fillVsrc);
    m_fillProg->addShaderFromSourceCode(QOpenGLShader::Fragment, fillFsrc);
    if (!m_fillProg->link()) {
        qDebug() << "[vgr] fill shader link failed:" << m_fillProg->log();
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
    m_tileProg = new QOpenGLShaderProgram();
    m_tileProg->addShaderFromSourceCode(QOpenGLShader::Vertex, tileVsrc);
    m_tileProg->addShaderFromSourceCode(QOpenGLShader::Fragment, tileFsrc);
    if (!m_tileProg->link()) {
        qDebug() << "[vgr] tile shader link failed:" << m_tileProg->log();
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
}

void VectorGpuRenderer::release()
{
    for (auto it = m_bufs.begin(); it != m_bufs.end(); ++it) {
        destroyBuffers(it.value());
    }
    m_bufs.clear();
    m_usedKeys.clear();
    if (m_vecProg) { delete m_vecProg; m_vecProg = nullptr; }
    if (m_fillProg) { delete m_fillProg; m_fillProg = nullptr; }
    if (m_tileProg) { delete m_tileProg; m_tileProg = nullptr; }
}

void VectorGpuRenderer::destroyBuffers(Buffers& b)
{
    QOpenGLExtraFunctions* glx = QOpenGLContext::currentContext()->extraFunctions();
    if (!glx) return;
    if (b.vao) glx->glDeleteVertexArrays(1, &b.vao);
    if (b.vboPos) glDeleteBuffers(1, &b.vboPos);
    if (b.vboCol) glDeleteBuffers(1, &b.vboCol);
    if (b.vboQuad) glDeleteBuffers(1, &b.vboQuad);
    if (b.vboW) glDeleteBuffers(1, &b.vboW);
    if (b.vboDepth) glDeleteBuffers(1, &b.vboDepth);
    if (b.vboClip) glDeleteBuffers(1, &b.vboClip);
    if (b.fillVao) glx->glDeleteVertexArrays(1, &b.fillVao);
    if (b.fillPos) glDeleteBuffers(1, &b.fillPos);
    if (b.fillCol) glDeleteBuffers(1, &b.fillCol);
    if (b.fillDepth) glDeleteBuffers(1, &b.fillDepth);
    if (b.fillClip) glDeleteBuffers(1, &b.fillClip);
    if (b.tileVao) glx->glDeleteVertexArrays(1, &b.tileVao);
    if (b.tileVbo) glDeleteBuffers(1, &b.tileVbo);
    for (GLuint t : b.texText) if (t) glDeleteTextures(1, &t);
    for (GLuint t : b.texImg) if (t) glDeleteTextures(1, &t);
    delete b.frame;
    b = Buffers{};
}

void VectorGpuRenderer::uploadBuffers(VectorLayer& layer, Buffers& buf)
{
    QOpenGLExtraFunctions* glx = QOpenGLContext::currentContext()->extraFunctions();
    if (!glx) return;

    if (buf.vao) { glx->glDeleteVertexArrays(1, &buf.vao); buf.vao = 0; }
    if (buf.vboPos) { glDeleteBuffers(1, &buf.vboPos); buf.vboPos = 0; }
    if (buf.vboCol) { glDeleteBuffers(1, &buf.vboCol); buf.vboCol = 0; }
    if (buf.vboQuad) { glDeleteBuffers(1, &buf.vboQuad); buf.vboQuad = 0; }
    if (buf.vboW) { glDeleteBuffers(1, &buf.vboW); buf.vboW = 0; }
    if (buf.vboDepth) { glDeleteBuffers(1, &buf.vboDepth); buf.vboDepth = 0; }
    if (buf.vboClip) { glDeleteBuffers(1, &buf.vboClip); buf.vboClip = 0; }
    if (buf.fillVao) { glx->glDeleteVertexArrays(1, &buf.fillVao); buf.fillVao = 0; }
    if (buf.fillPos) { glDeleteBuffers(1, &buf.fillPos); buf.fillPos = 0; }
    if (buf.fillCol) { glDeleteBuffers(1, &buf.fillCol); buf.fillCol = 0; }
    if (buf.fillDepth) { glDeleteBuffers(1, &buf.fillDepth); buf.fillDepth = 0; }
    if (buf.fillClip) { glDeleteBuffers(1, &buf.fillClip); buf.fillClip = 0; }

    if (!layer.fillVerts().isEmpty()) {
        glx->glGenVertexArrays(1, &buf.fillVao);
        glx->glBindVertexArray(buf.fillVao);

        glGenBuffers(1, &buf.fillPos);
        glBindBuffer(GL_ARRAY_BUFFER, buf.fillPos);
        glBufferData(GL_ARRAY_BUFFER, layer.fillVerts().size() * sizeof(float),
                     layer.fillVerts().constData(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);

        glGenBuffers(1, &buf.fillCol);
        glBindBuffer(GL_ARRAY_BUFFER, buf.fillCol);
        glBufferData(GL_ARRAY_BUFFER, layer.fillColors().size() * sizeof(uint8_t),
                     layer.fillColors().constData(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4 * sizeof(uint8_t), nullptr);

        glGenBuffers(1, &buf.fillDepth);
        glBindBuffer(GL_ARRAY_BUFFER, buf.fillDepth);
        glBufferData(GL_ARRAY_BUFFER, layer.fillDepths().size() * sizeof(float),
                     layer.fillDepths().constData(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);

        if (!layer.fillClipIdx().isEmpty()) {
            glGenBuffers(1, &buf.fillClip);
            glBindBuffer(GL_ARRAY_BUFFER, buf.fillClip);
            glBufferData(GL_ARRAY_BUFFER, layer.fillClipIdx().size() * sizeof(float),
                         layer.fillClipIdx().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(3);
            glVertexAttribPointer(3, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
        }

        glx->glBindVertexArray(0);
        buf.fillVerts = layer.fillVerts().size() / 2;
    }

    if (!layer.widths().isEmpty()) {
        glx->glGenVertexArrays(1, &buf.vao);
        glx->glBindVertexArray(buf.vao);

        static const float quadVerts[8] = { 0,0, 0,1, 1,0, 1,1 };
        glGenBuffers(1, &buf.vboQuad);
        glBindBuffer(GL_ARRAY_BUFFER, buf.vboQuad);
        glBufferData(GL_ARRAY_BUFFER, sizeof(quadVerts), quadVerts, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
        glx->glVertexAttribDivisor(0, 0);

        glGenBuffers(1, &buf.vboPos);
        glBindBuffer(GL_ARRAY_BUFFER, buf.vboPos);
        glBufferData(GL_ARRAY_BUFFER, layer.verts().size() * sizeof(float),
                     layer.verts().constData(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
        glx->glVertexAttribDivisor(1, 1);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                              reinterpret_cast<void*>(2 * sizeof(float)));
        glx->glVertexAttribDivisor(2, 1);

        glGenBuffers(1, &buf.vboCol);
        glBindBuffer(GL_ARRAY_BUFFER, buf.vboCol);
        glBufferData(GL_ARRAY_BUFFER, layer.colors().size() * sizeof(uint8_t),
                     layer.colors().constData(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(3);
        glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4 * sizeof(uint8_t), nullptr);
        glx->glVertexAttribDivisor(3, 1);

        glGenBuffers(1, &buf.vboW);
        glBindBuffer(GL_ARRAY_BUFFER, buf.vboW);
        glBufferData(GL_ARRAY_BUFFER, layer.widths().size() * sizeof(float),
                     layer.widths().constData(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(4);
        glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
        glx->glVertexAttribDivisor(4, 1);

        glGenBuffers(1, &buf.vboDepth);
        glBindBuffer(GL_ARRAY_BUFFER, buf.vboDepth);
        glBufferData(GL_ARRAY_BUFFER, layer.depths().size() * sizeof(float),
                     layer.depths().constData(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(5);
        glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
        glx->glVertexAttribDivisor(5, 1);

        if (!layer.clipIdx().isEmpty()) {
            glGenBuffers(1, &buf.vboClip);
            glBindBuffer(GL_ARRAY_BUFFER, buf.vboClip);
            glBufferData(GL_ARRAY_BUFFER, layer.clipIdx().size() * sizeof(float),
                         layer.clipIdx().constData(), GL_STATIC_DRAW);
            glEnableVertexAttribArray(6);
            glVertexAttribPointer(6, 1, GL_FLOAT, GL_FALSE, sizeof(float), nullptr);
            glx->glVertexAttribDivisor(6, 1);
        }

        glx->glBindVertexArray(0);
        buf.segs = layer.widths().size();
    }

    if (!buf.tileVao) {
        glx->glGenVertexArrays(1, &buf.tileVao);
        glx->glBindVertexArray(buf.tileVao);
        GLuint tileVbo = 0;
        static const float tileQuad[] = { 0,0, 0,1, 1,0, 1,1 };
        glGenBuffers(1, &tileVbo);
        buf.tileVbo = tileVbo;
        glBindBuffer(GL_ARRAY_BUFFER, tileVbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(tileQuad), tileQuad, GL_STATIC_DRAW);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), nullptr);
        glx->glBindVertexArray(0);
    }

    buf.uploaded = true;

    buf.bytes = qint64(layer.verts().size() + layer.colors().size()
                        + layer.widths().size() + layer.depths().size()
                        + layer.clipIdx().size() + layer.fillVerts().size()
                        + layer.fillColors().size() + layer.fillDepths().size()
                        + layer.fillClipIdx().size()) * 4;
}

void VectorGpuRenderer::draw(VectorLayer& layer, const QMatrix4x4& mvp,
                             const QSize& viewportPx, float pxPerPt)
{
    if (!layer.isReady()) return;
    if (layer.widths().isEmpty() && layer.fillVerts().isEmpty() &&
        layer.textTiles().isEmpty() && layer.imageTiles().isEmpty()) return;

    QOpenGLExtraFunctions* glx = QOpenGLContext::currentContext()->extraFunctions();
    if (!glx) return;

    const quint64 uid = layer.uid();
    // Evict before taking a reference: removing another QHash entry can move this one.
    constexpr qint64 kGpuBudget = 256LL * 1024 * 1024;
    qint64 total = 0;
    for (auto it = m_bufs.cbegin(); it != m_bufs.cend(); ++it) total += it.value().bytes;
    for (auto it = m_bufs.begin(); it != m_bufs.end() && total > kGpuBudget; ) {
        if (it.key() == uid) { ++it; continue; }
        total -= it.value().bytes;
        destroyBuffers(it.value());
        it = m_bufs.erase(it);
    }
    Buffers& buf = m_bufs[uid];
    m_usedKeys.insert(uid);

    const quint32 gen = layer.tilesGeneration();
    const int expectedSegs = layer.widths().size();
    const int expectedFillVerts = layer.fillVerts().size() / 2;

    const bool needRebuild = !buf.uploaded
                          || buf.segs != expectedSegs
                          || buf.fillVerts != expectedFillVerts
                          || buf.tilesGen != gen;

    if (needRebuild) {
        qDebug() << "[vgr] rebuild buffers uid=" << uid
                 << "segs=" << expectedSegs
                 << "fillVerts=" << expectedFillVerts
                 << "tilesGen=" << gen;
        destroyBuffers(buf);
        uploadBuffers(layer, buf);
        buf.tilesGen = gen;
    }

    GLint target = 0, viewport[4], scissor[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_SCISSOR_BOX, scissor);
    const bool clipped = glIsEnabled(GL_SCISSOR_TEST);
    const QRect clip = clipped ? QRect(scissor[0], scissor[1], scissor[2], scissor[3])
                               : QRect(viewport[0], viewport[1], viewport[2], viewport[3]);
    const QSize size(viewport[2], viewport[3]);
    const bool resized = !buf.frame || buf.frame->size() != size;
    if (resized) {
        delete buf.frame;
        QOpenGLFramebufferObjectFormat format;
        format.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
        buf.frame = new QOpenGLFramebufferObject(size, format);
        buf.bytes -= buf.frameBytes;
        buf.frameBytes = buf.frame->isValid() ? qint64(size.width()) * size.height() * 8 : 0;
        buf.bytes += buf.frameBytes;
    }
    const bool cached = buf.frame->isValid();
    const bool changed = resized || needRebuild || buf.frameMvp != mvp
        || buf.frameViewport != viewportPx || buf.frameClip != clip
        || buf.framePxPerPt != pxPerPt || buf.frameCovFloor != m_covFloor;
    if (changed || !cached) {
        buf.frameMvp = mvp;
        buf.frameViewport = viewportPx;
        buf.frameClip = clip;
        buf.framePxPerPt = pxPerPt;
        buf.frameCovFloor = m_covFloor;
        buf.nextStroke = buf.nextImage = buf.nextText = 0;
        buf.started = buf.complete = false;
        if (cached) {
            // Keep the original paper pixels; retained colour/depth avoids repainting alpha twice.
            glDisable(GL_SCISSOR_TEST);
            glx->glBindFramebuffer(GL_READ_FRAMEBUFFER, GLuint(target));
            glx->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, buf.frame->handle());
            glx->glBlitFramebuffer(viewport[0], viewport[1], viewport[0] + size.width(), viewport[1] + size.height(),
                                  0, 0, size.width(), size.height(), GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }
    auto present = [&] {
        if (!cached) return;
        glEnable(GL_SCISSOR_TEST);
        glScissor(clip.x(), clip.y(), clip.width(), clip.height());
        glx->glBindFramebuffer(GL_READ_FRAMEBUFFER, buf.frame->handle());
        glx->glBindFramebuffer(GL_DRAW_FRAMEBUFFER, GLuint(target));
        glx->glBlitFramebuffer(0, 0, size.width(), size.height(),
                              viewport[0], viewport[1], viewport[0] + size.width(), viewport[1] + size.height(),
                              GL_COLOR_BUFFER_BIT, GL_NEAREST);
        glx->glBindFramebuffer(GL_FRAMEBUFFER, GLuint(target));
        glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
        glScissor(scissor[0], scissor[1], scissor[2], scissor[3]);
        if (!clipped) glDisable(GL_SCISSOR_TEST);
    };
    if (cached && buf.complete) {
        present();
        return;
    }
    if (cached) {
        buf.frame->bind();
        glViewport(0, 0, size.width(), size.height());
        glDisable(GL_STENCIL_TEST);
        glDisable(GL_CULL_FACE);
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glEnable(GL_SCISSOR_TEST);
        glScissor(clip.x() - viewport[0], clip.y() - viewport[1], clip.width(), clip.height());
    }
    const bool firstSlice = !buf.started;
    buf.started = true;

    GLboolean blendWasOn = glIsEnabled(GL_BLEND);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    if (firstSlice) glClear(GL_DEPTH_BUFFER_BIT);

    auto uploadClips = [&](QOpenGLShaderProgram* prog) {
        if (!prog) return;
        const QVector<QRectF>& cl = layer.clips();
        // T13 (GOP 18/12 muc 2): 1 lan tra vi tri mang + 1 lenh tai ca 64 phan tu (thay 64 lan tra ten + QString).
        QVector4D arr[64];
        for (int i = 0; i < 64; ++i) {
            const QRectF r = (i < cl.size()) ? cl[i] : QRectF();
            arr[i] = QVector4D(float(r.x()), float(r.y()), float(r.width()), float(r.height()));
        }
        const int loc = prog->uniformLocation("uClips[0]");
        if (loc >= 0) prog->setUniformValueArray(loc, arr, 64);
    };

    if (firstSlice && m_fillProg && buf.fillVao && !layer.fillVerts().isEmpty()) {
        m_fillProg->bind();
        m_fillProg->setUniformValue(m_fillMvpLoc, mvp);
        uploadClips(m_fillProg);
        glx->glBindVertexArray(buf.fillVao);

        // Luot 1: chi ve fill DUC. Fill trong suot de sau cung (giong che do don).
        const int opaqueVerts = layer.fillOpaqueFloats() / 2;
        if (opaqueVerts > 0) glDrawArrays(GL_TRIANGLES, 0, opaqueVerts);

        glx->glBindVertexArray(0);
        m_fillProg->release();
    }

    if (m_vecProg && buf.vao && !layer.widths().isEmpty()) {
        m_vecProg->bind();
        m_vecProg->setUniformValue(m_vecMvpLoc, mvp);
        uploadClips(m_vecProg);
        glUniform2f(m_vecViewportLoc, float(viewportPx.width()), float(viewportPx.height()));
        glUniform1f(m_vecPxPerPtLoc, pxPerPt);
        glUniform1f(m_vecCovFloorLoc, m_covFloor);

        glx->glBindVertexArray(buf.vao);
        if (cached) {
            auto offset = [&](int index) {
                glBindBuffer(GL_ARRAY_BUFFER, buf.vboPos);
                glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                                      reinterpret_cast<void*>(quintptr(index) * 4 * sizeof(float)));
                glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                                      reinterpret_cast<void*>((quintptr(index) * 4 + 2) * sizeof(float)));
                glBindBuffer(GL_ARRAY_BUFFER, buf.vboCol);
                glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, 4,
                                      reinterpret_cast<void*>(quintptr(index) * 4));
                const GLuint buffers[] = {buf.vboW, buf.vboDepth, buf.vboClip};
                for (int i = 0; i < 3; ++i) {
                    if (!buffers[i]) continue;
                    glBindBuffer(GL_ARRAY_BUFFER, buffers[i]);
                    glVertexAttribPointer(4 + i, 1, GL_FLOAT, GL_FALSE, sizeof(float),
                                          reinterpret_cast<void*>(quintptr(index) * sizeof(float)));
                }
            };
            QElapsedTimer slice;
            slice.start();
            int batch = 128;
            while (buf.nextStroke < buf.segs && slice.elapsed() < 32) {
                offset(buf.nextStroke);
                const int count = qMin(batch, buf.segs - buf.nextStroke);
                const qint64 start = slice.elapsed();
                glx->glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);
                glFinish();
                buf.nextStroke += count;
                if (slice.elapsed() - start < 2) batch = qMin(batch * 2, 16384);
            }
            offset(0);
        } else {
            glx->glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, buf.segs);
            buf.nextStroke = buf.segs;
        }
        glx->glBindVertexArray(0);
        m_vecProg->release();
    }

    auto drawTilesLocal = [&](const QVector<TextTile>& tiles, QVector<GLuint>& texs, int& next) {
        if (tiles.isEmpty()) return;
        if (texs.size() != tiles.size()) {
            for (GLuint t : texs) if (t) glDeleteTextures(1, &t);
            texs.fill(0, tiles.size());
        }
        QMatrix4x4 inv = mvp.inverted();
        auto project = [&](float cx, float cy) -> QPointF {
            QVector4D v = inv * QVector4D(cx, cy, 0, 1);
            return (v.w() != 0.f) ? QPointF(v.x() / v.w(), v.y() / v.w()) : QPointF();
        };
        QRectF visPt = QRectF(project(-1.f, 1.f), project(1.f, -1.f)).normalized();

        for (; next < tiles.size(); ++next) {
            const int i = next;
            const TextTile& tt = tiles[i];
            if (!visPt.intersects(tt.rectPt)) continue;
            QRectF drawRect = tt.rectPt;
            if (texs[i] == 0) {
                // 🔴 1027 (CHECKLIST 6.3): trang CAD ~2000 tile chu — tao het texture + mipmap trong
                // MOT khung = dung hinh 200–300 ms tren luong giao dien (log Windows: "vgr.draw ms= 204").
                // Moi khung chi tao them trong ngan sach thoi gian; tile chua co se hien o khung ke
                // tiep (nguoi goi ve lai khi takePendingUploads()). Luon tao it nhat kMinUploads tile
                // de khong bao gio doi.
                if (m_uploadedThisDraw >= kMinUploadsPerDraw && m_uploadClock.elapsed() >= kUploadBudgetMs) {
                    m_pendingUploads = true;
                    break;
                }
                ++m_uploadedThisDraw;
                glGenTextures(1, &texs[i]);
                glBindTexture(GL_TEXTURE_2D, texs[i]);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                if (tt.isAlpha) {
                    const QImage& src = tt.img;
                    glPixelStorei(GL_UNPACK_ROW_LENGTH, src.bytesPerLine());
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, src.width(), src.height(), 0,
                                 GL_RED, GL_UNSIGNED_BYTE, src.constBits());
                    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
                } else {
                    QImage src = tt.img.convertToFormat(QImage::Format_RGBA8888);
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, src.width(), src.height(), 0,
                                 GL_RGBA, GL_UNSIGNED_BYTE, src.constBits());
                }
                // 🔴 CHI sinh mipmap cho tile CHU (anh mot kenh alpha). Tile ANH la RGBA
                //    KHONG nhan san alpha: diem trong suot co RGB = den, mipmap tron chung
                //    vao lam anh nga den khi thu nho (bug logo o che do don, da va 19/08).
                //    Anh khong mipmap chi hoi ram rang cua khi thu rat nho — doi lai mau DUNG.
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
        }
    };

    // Tile (anh + chu) la lop ban trong suot, KHONG duoc ghi chieu sau: mot tile anh do duc 34%
    // ma ghi depth se loai cac tile CHU ve sau qua phep kiem chieu sau, du chu phai hien ra o
    // cac khe ho. (Giong PdfGpuView.cpp truoc khoi tile.)
    glDepthMask(GL_FALSE);

    const bool geometryDone = buf.nextStroke >= buf.segs;
    if (geometryDone && m_tileProg && buf.tileVao) {
        m_tileProg->bind();
        glUniformMatrix4fv(m_tileMvpLoc, 1, GL_FALSE, mvp.constData());
        uploadClips(m_tileProg);
        glx->glBindVertexArray(buf.tileVao);
        m_uploadedThisDraw = 0;
        m_uploadClock.start();
        drawTilesLocal(layer.imageTiles(), buf.texImg, buf.nextImage);
        if (buf.nextImage == layer.imageTiles().size())
            drawTilesLocal(layer.textTiles(), buf.texText, buf.nextText);
        glx->glBindVertexArray(0);
        m_tileProg->release();
    }

    // Luot 2: fill TRONG SUOT — ve sau cung de tron alpha dung thu tu nhu che do don
    // (PdfGpuView.cpp:2268-2276). Thieu luot nay lam mat cac net rat mo.
    buf.complete = geometryDone && buf.nextImage == layer.imageTiles().size()
                                && buf.nextText == layer.textTiles().size();
    if (buf.complete && m_fillProg && buf.fillVao && !layer.fillVerts().isEmpty()) {
        const int allVerts    = layer.fillVerts().size() / 2;
        const int opaqueVerts = layer.fillOpaqueFloats() / 2;
        const int alphaVerts  = allVerts - opaqueVerts;
        if (alphaVerts > 0) {
            m_fillProg->bind();
            m_fillProg->setUniformValue(m_fillMvpLoc, mvp);
            uploadClips(m_fillProg);
            glx->glBindVertexArray(buf.fillVao);
            glDrawArrays(GL_TRIANGLES, opaqueVerts, alphaVerts);
            glx->glBindVertexArray(0);
            m_fillProg->release();
        }
    }

    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    if (!blendWasOn) glDisable(GL_BLEND);
    m_pendingUploads = !buf.complete;
    present();

    {
        static QHash<quint64, quint32> s_logged;
        quint32 loggedGen = s_logged.value(uid, 0xFFFFFFFFu);
        if (buf.complete && loggedGen != gen) {
            s_logged[uid] = gen;
            qDebug() << "[vgr] draw page-layer uid=" << uid
                     << "segs=" << buf.segs
                     << "fills=" << buf.fillVerts
                     << "tiles=" << (layer.textTiles().size() + layer.imageTiles().size());
        }
    }
}
