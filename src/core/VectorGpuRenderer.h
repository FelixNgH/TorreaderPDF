#pragma once
#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QVector>
#include <QSize>
#include <QRect>
#include <QMatrix4x4>
#include <QOpenGLFunctions>
#include <QOpenGLFramebufferObject>
#include <QOpenGLShaderProgram>
#include "core/VectorLayer.h"

class VectorGpuRenderer : protected QOpenGLFunctions {
public:
    void initialize();
    void release();
    void draw(VectorLayer& layer, const QMatrix4x4& mvp, const QSize& viewportPx, float pxPerPt);
    // Unfinished geometry or tiles need another frame. Reading clears the notification.
    bool takePendingUploads() { const bool p = m_pendingUploads; m_pendingUploads = false; return p; }
    void setCovFloor(float v) { m_covFloor = v; }

private:
    struct Buffers {
        GLuint vao = 0, vboPos = 0, vboCol = 0, vboQuad = 0, vboW = 0, vboDepth = 0, vboClip = 0;
        GLuint fillVao = 0, fillPos = 0, fillCol = 0, fillDepth = 0, fillClip = 0;
        GLuint tileVao = 0, tileVbo = 0;   // T13: giu handle VBO de glDeleteBuffers khi huy (tranh ro VRAM)
        QVector<GLuint> texText, texImg;
        quint32 tilesGen = 0xFFFFFFFFu;
        int segs = 0, fillVerts = 0;
        bool uploaded = false;
        qint64 bytes = 0;
        QOpenGLFramebufferObject* frame = nullptr;
        qint64 frameBytes = 0;
        QMatrix4x4 frameMvp;
        QSize frameViewport;
        QRect frameClip;
        float framePxPerPt = 0, frameCovFloor = 0;
        int nextStroke = 0, nextImage = 0, nextText = 0;
        bool started = false, complete = false;
    };
    QHash<quint64, Buffers> m_bufs;
    QSet<quint64> m_usedKeys;
    static constexpr int kUploadBudgetMs = 12;    // ngan sach tao texture tile moi khung
    static constexpr int kMinUploadsPerDraw = 8;
    QElapsedTimer m_uploadClock;
    int  m_uploadedThisDraw = 0;
    bool m_pendingUploads = false;

    QOpenGLShaderProgram* m_vecProg = nullptr;
    int m_vecMvpLoc = -1, m_vecViewportLoc = -1, m_vecPxPerPtLoc = -1, m_vecCovFloorLoc = -1;

    QOpenGLShaderProgram* m_fillProg = nullptr;
    int m_fillMvpLoc = -1;

    QOpenGLShaderProgram* m_tileProg = nullptr;
    int m_tileMvpLoc = -1, m_tileRectLoc = -1, m_tileDepthLoc = -1, m_tileTexLoc = -1;
    int m_tileIsAlphaLoc = -1, m_tileColorLoc = -1, m_tileClipIdxLoc = -1;   // T13: uClipIdx cache 1 lan (khong tra cuu moi tile)
    // DE 24/12 04h41 muc 3: net < 1 px phai do DAC nhu PDFium (hairline 1 px den, khong xam). 0.85 lam net
    // truc den thanh xam khi bat Edit (lop vector thay lop raster). Co the chinh bang TORREADER_VEC_COV_FLOOR.
    float m_covFloor = 1.0f;

    void uploadBuffers(VectorLayer& layer, Buffers& buf);
    void destroyBuffers(Buffers& buf);
};
