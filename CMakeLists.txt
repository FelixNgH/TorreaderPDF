cmake_minimum_required(VERSION 3.25)
option(TR_EDIT_BETA "Build the isolated offline Edit PDF beta" OFF)
option(TR_EDIT_RUN_EDGE_TESTS "Register known Redact edge-limit tests" OFF)
if(TR_EDIT_BETA)
    project(TorReader VERSION 2.6.0 LANGUAGES CXX)
else()
    project(TorReader VERSION 2.5.0 LANGUAGES CXX)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(TORREADER_NO_PDFIUM)
    set(CMAKE_AUTOMOC OFF)
    set(CMAKE_AUTORCC OFF)
    set(CMAKE_AUTOUIC OFF)
else()
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
    set(CMAKE_AUTOUIC ON)
endif()

# Output to build/bin
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Khong co co /utf-8 thi MSVC doc nguon theo codepage ANSI, moi chuoi UTF-8 trong ma se thanh mojibake, con GCC tren Linux van dung nen loi CHI HIEN TREN WINDOWS.
if(MSVC)
    add_compile_options(/utf-8)
    # 🔴 0928 LƯỢT 16 — PDB CHO BẢN RELEASE. Crash c0000005 offset 0x179a35 (28/09)
    # không giải được vì Release không có symbol. /Zi + /DEBUG /OPT:REF /OPT:ICF:
    # exe vẫn tối ưu y nguyên, chỉ kèm .pdb để lần văng sau dịch được offset ra
    # file:dòng. /OPT:REF /OPT:ICF vốn đã là mặc định Release của CMake — ghi lại
    # cho chắc vì /DEBUG bật incremental info nếu thiếu.
    add_compile_options($<$<CONFIG:Release>:/Zi>)
    add_link_options($<$<CONFIG:Release>:/DEBUG> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
    set(CMAKE_PDB_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
endif()

option(TORREADER_NO_PDFIUM "Skip PDFium + PDF dependencies (utility build)" OFF)
option(TORREADER_STORE_BUILD "Build for Microsoft Store (no self-update prompt)" OFF)
# Keep the existing beta version label for builds that already pass this flag.
option(TR_BETA_NO_AI "Append the beta1 version label" OFF)
# 🔴 LƯỢT 28 (Thử B): -DTORREADER_SEGHEAP=ON thi rc.exe nhan /D TORREADER_SEGHEAP
# va nhúng resources/TorReader.manifest (heapType SegmentHeap) vao exe.
# LƯỢT 28 CHỐT MẶC ĐỊNH ON theo SỐ: bench 1 process mo-dong f3 x4 —
#   NT/legacy heap: 7,1/7,9/17,3/48,2 s (leo 6,8x)   SegmentHeap: 8,3/9,3/9,2/9,9 s (1,2x)
# Tat bang -DTORREADER_SEGHEAP=OFF (hoi tran khi can so sanh).
option(TORREADER_SEGHEAP "Embed Windows SegmentHeap manifest" ON)

# ── OpenSSL (vcpkg) — PdfSigner verify + sign (CMS/PKCS12) ───────────────────
if(NOT TORREADER_NO_PDFIUM)
    find_package(OpenSSL REQUIRED)
else()
    # Stub so CMake resolves the target name in generator expressions
    add_library(OpenSSL::Crypto INTERFACE IMPORTED)
endif()

# ── Qt6 ──────────────────────────────────────────────────────────────────────
find_package(Qt6 REQUIRED COMPONENTS
    Core Widgets Gui Concurrent PrintSupport OpenGL OpenGLWidgets Network Sql Svg
)

# TR-A1: WebP for feedback snapshots (vcpkg: libwebp -> WebP::webp).
find_package(WebP CONFIG REQUIRED)

# ── ZLIB (giai nen .tar.gz goi OCR) ──────────────────────────────────────────
find_package(ZLIB REQUIRED)

# TR-T2: libtiff (LibTIFF license, kieu BSD) cho Convert to/from PDF dinh dang TIFF.
find_path(TIFF_INCLUDE NAMES tiffio.h HINTS "${CMAKE_PREFIX_PATH}/include" "$ENV{VCPKG_ROOT}/installed/x64-windows/include")
find_library(TIFF_LIB NAMES tiff HINTS "${CMAKE_PREFIX_PATH}/lib" "$ENV{VCPKG_ROOT}/installed/x64-windows/lib")
if(NOT TIFF_LIB OR NOT TIFF_INCLUDE)
    find_package(TIFF QUIET)
    if(TIFF_FOUND)
        set(TIFF_TARGET TIFF::TIFF)
    endif()
endif()
if(NOT TIFF_TARGET)
    if(TIFF_LIB AND TIFF_INCLUDE)
        add_library(tiff_imported UNKNOWN IMPORTED)
        set_target_properties(tiff_imported PROPERTIES
            IMPORTED_LOCATION "${TIFF_LIB}"
            INTERFACE_INCLUDE_DIRECTORIES "${TIFF_INCLUDE}")
        set(TIFF_TARGET tiff_imported)
    else()
        message(FATAL_ERROR "libtiff khong tim thay. Cai bang: vcpkg install tiff")
    endif()
endif()

# ── PDFium (pdfium-binaries pre-built, optional) ─────────────────────────────
set(PDFIUM_DIR "${CMAKE_SOURCE_DIR}/third_party/pdfium" CACHE PATH "PDFium directory")
if(NOT TORREADER_NO_PDFIUM)
add_library(pdfium SHARED IMPORTED)
if(WIN32)
    set(_pdfium_dll "${PDFIUM_DIR}/bin/pdfium.dll")
    set(_pdfium_lib "${PDFIUM_DIR}/lib/pdfium.dll.lib")
    if(NOT EXISTS "${_pdfium_lib}")
        set(_pdfium_lib "${PDFIUM_DIR}/lib/pdfium.lib")
    endif()
    if(NOT EXISTS "${_pdfium_dll}" OR NOT EXISTS "${_pdfium_lib}")
        message(FATAL_ERROR "PDFium không tìm thấy tại ${PDFIUM_DIR}. Xem README để tải pdfium-binaries.")
    endif()
    set_target_properties(pdfium PROPERTIES
        IMPORTED_LOCATION "${_pdfium_dll}"
        IMPORTED_IMPLIB   "${_pdfium_lib}"
        INTERFACE_INCLUDE_DIRECTORIES "${PDFIUM_DIR}/include"
    )
else()
    find_library(PDFIUM_LIB NAMES pdfium PATHS "${PDFIUM_DIR}/lib" NO_DEFAULT_PATH)
    if(NOT PDFIUM_LIB)
        message(WARNING "PDFium không tìm thấy. Building without PDF support.")
    else()
        set_target_properties(pdfium PROPERTIES
            IMPORTED_LOCATION "${PDFIUM_LIB}"
            INTERFACE_INCLUDE_DIRECTORIES "${PDFIUM_DIR}/include"
        )
    endif()
endif()
else()
    # Stub target so linker references don't break
    add_library(pdfium INTERFACE)
endif()
# ── QPDF (Apache 2.0, optional in AI-only mode) ──────────────────────────────
if(NOT TORREADER_NO_PDFIUM)
find_package(PkgConfig QUIET)
find_library(QPDF_LIB NAMES qpdf
    HINTS "${CMAKE_SOURCE_DIR}/third_party/qpdf/lib"
    NO_DEFAULT_PATH)
find_path(QPDF_INCLUDE NAMES qpdf/QPDF.hh
    HINTS "${CMAKE_SOURCE_DIR}/third_party/qpdf/include"
    NO_DEFAULT_PATH)
if(NOT QPDF_LIB OR NOT QPDF_INCLUDE)
    find_package(qpdf CONFIG QUIET)
    if(NOT qpdf_FOUND)
        message(FATAL_ERROR "QPDF không tìm thấy. Cài bằng: vcpkg install qpdf hoặc apt install libqpdf-dev")
    endif()
    set(QPDF_TARGET qpdf::libqpdf)
else()
    add_library(qpdf::qpdf UNKNOWN IMPORTED)
    set_target_properties(qpdf::qpdf PROPERTIES
        IMPORTED_LOCATION "${QPDF_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${QPDF_INCLUDE}"
    )
    set(QPDF_TARGET qpdf::qpdf)
endif()
else()
    # QPDF not needed for AI-only build — stub empty variable
    set(QPDF_TARGET "")
    set(qpdf_FOUND FALSE)
    # Create stub so CMake resolves target name references
    add_library(qpdf_stub INTERFACE)
    set(QPDF_TARGET qpdf_stub)
endif()

# ── Tesseract OCR (Apache 2.0) ───────────────────────────────────────────────
# Khong tim thay Tesseract => FELIXPDF_ENABLE_OCR=OFF, app VAN build duoc
# (OcrEngine la stub: available()=false kem ly do, UI hien ly do do).
#   Windows: vcpkg da cai tesseract55 -> find_package(Tesseract CONFIG)
#   Linux  : goi he thong hoac PKG_CONFIG_PATH tro toi bo cai rieng.
#            Khi cau hinh: dat PKG_CONFIG_SYSROOT_DIR + PKG_CONFIG_PATH.
#            KHONG hardcode duong dan — may khac co tesseract he thong van chay.
set(FELIXPDF_ENABLE_OCR OFF)
set(TESSERACT_TARGET "")

find_package(PkgConfig QUIET)

if(WIN32)
    find_package(Tesseract CONFIG QUIET)
    if(Tesseract_FOUND)
        set(FELIXPDF_ENABLE_OCR ON)
        set(TESSERACT_TARGET Tesseract::libtesseract)
    endif()
elseif(PkgConfig_FOUND)
    pkg_check_modules(TESSERACT_PC QUIET IMPORTED_TARGET tesseract lept)
    if(TESSERACT_PC_FOUND)
        set(FELIXPDF_ENABLE_OCR ON)
        set(TESSERACT_TARGET PkgConfig::TESSERACT_PC)
    endif()
endif()

if(NOT FELIXPDF_ENABLE_OCR)
    message(WARNING "Tesseract khong tim thay — OCR bi tat. App van build duoc.")
endif()

# ── Leptonica (BSD-2-Clause) — TR-T3: deskew / denoise / binarize ────────────
# Tesseract da keo leptonica theo; o day chi can co target de lien ket truc tiep.
if(NOT TORREADER_NO_PDFIUM)
    find_package(Leptonica CONFIG QUIET)
endif()

# ── Sources ───────────────────────────────────────────────────────────────────
set(SOURCES
    src/main.cpp
    src/ui/BrandTheme.cpp

    # Core PDF engine (disabled when building AI-only without PDFium)
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:
    src/core/PdfDocument.cpp
    src/core/RenderWorker.cpp
    src/core/PdfViewRotate.cpp
    # TR-T1 (2.5.0): bo cong cu PDF cho menu Tools (qpdf + PDFium)
    src/core/PdfToolKit.cpp
    # TR-T3 (2.5.0): Page Layout / Add to Pages / Sanitize / Sign / OCR / Convert
    src/core/PdfT3.cpp
    # TR-T1 muc 4: may in ao "TorReader PDF" + nghe thu muc spool
    src/core/VirtualPrinter.cpp
    src/core/SpoolWatcher.cpp
    # TR-T1 nhom Compare & Inspect: so sanh 2 PDF + metadata/phong + tep dinh kem
    src/core/PdfCompare.cpp
    src/core/CrossCheckProject.cpp
    src/core/PdfInspect.cpp
    src/core/PdfConvert.cpp
    src/core/PdfExport.cpp
    src/core/PdfRedact.cpp
    src/core/PdfForm.cpp
    src/core/PdfRenderer.cpp
    src/core/SingleInstance.cpp
    src/core/TileCacheFile.cpp
    src/core/ThumbnailRenderPool.cpp
    src/core/PdfEditor.cpp
    src/core/TextSearch.cpp
    src/core/TextSelection.cpp
    src/core/UpdateChecker.cpp
    src/core/GoogleAuth.cpp
    src/core/Translator.cpp
    src/core/VectorLayer.cpp
    src/core/VectorCacheFile.cpp
    src/core/VectorGpuRenderer.cpp
    src/core/ForeignAnnotLayer.cpp
    src/core/PdfLinks.cpp
    src/core/PageCache.cpp
    src/core/PreviewCache.cpp
    # TR-AG6: bo nhan dien PDF ky hon (mo hinh doi tuong trang) — dung chung
    src/core/PdfStruct.cpp
    src/core/GeomSimplify.cpp
    src/core/AtomicFileReplace.cpp
    src/core/EarlyOpen.cpp
    src/core/EarlyPreview.cpp
    src/core/ShellThumb.cpp

    # Annotations
    src/annotations/AnnotationLayer.cpp
    src/annotations/AnnotationTool.cpp
    src/annotations/AnnotationManager.cpp

    # Print
    src/core/PdfPrinter.cpp

    # Signer
    src/core/PdfSigner.cpp

    # UI
    src/ui/MainWindow.cpp
    src/ui/PdfView.cpp
    src/ui/PdfGpuView.cpp
    src/ui/ThumbnailPanel.cpp
    src/ui/WinOpenDialog.cpp
    src/ui/ToolsPanel.cpp
    src/ui/SearchPanel.cpp
    src/ui/OcrPanel.cpp
    src/ui/SignaturePanel.cpp
    src/ui/FindBar.cpp
    src/ui/WelcomePage.cpp
    src/ui/ContinuousView.cpp
    src/ui/ToolBar.cpp
    src/ui/ToolbarIcons.cpp
    src/ui/UiProbe.cpp
    src/ui/UiAutomation.cpp
    # TR-AG1: Settings — noi duy nhat bat 3 tinh nang mo rong
    src/ui/MergeDialog.cpp
    # TR-T1: menu Tools + sidebar Tools + hop thoai tham so + may in ao
    src/ui/ToolCatalog.cpp
    src/ui/ToolsSidebar.cpp
    src/ui/ToolRunDialog.cpp
    # TR-T3: hộp thoại tham số (có huỷ) + sửa bookmark + kiểm chữ ký
    src/ui/T3Dialogs.cpp
    src/ui/PrinterDialog.cpp
    # TR-T1 nhom Compare & Inspect
    src/ui/CompareDialog.cpp
    src/ui/CrossCheckDialog.cpp
    src/ui/InfoDialog.cpp
    src/ui/AttachDialog.cpp
    src/ui/ConvertDialogs.cpp
    src/ui/RedactGeometry.cpp
    src/ui/SignDialog.cpp
    src/ui/PrintDialog.cpp
    src/ui/AboutDialog.cpp
    src/ui/NoteInputDialog.cpp
    src/ui/UpdateBanner.cpp
    src/ui/GateDialog.cpp
    src/ui/TranslationPopup.cpp
    src/ui/NotificationBar.cpp
    >
)

set(HEADERS
    src/ui/BrandTheme.h
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:
    src/core/DocTaskGate.h
    src/core/PdfDocument.h
    src/core/PdfToolKit.h
    src/core/PdfT3.h
    src/core/VirtualPrinter.h
    src/core/SpoolWatcher.h
    src/core/PdfRenderer.h
    src/core/TileCacheFile.h
    src/core/PdfEditor.h
    src/core/PdfSigner.h
    src/core/PdfPrinter.h
    src/core/TextSearch.h
    src/core/TextSelection.h
    src/core/UpdateChecker.h
    src/core/GoogleAuth.h
    src/core/Translator.h
    src/core/VectorLayer.h
    src/core/VectorCacheFile.h
    src/core/VectorGpuRenderer.h
    src/core/OwnAnnotHideGuard.h
    src/core/ForeignAnnotLayer.h
    src/core/PdfLinks.h
    src/core/ExtFeatures.h
    src/core/PdfStruct.h
    src/core/GeomSimplify.h
    src/annotations/AnnotationLayer.h
    src/annotations/AnnotationTool.h
    src/annotations/AnnotationTypes.h
    src/annotations/AnnotationManager.h
    src/ui/MainWindow.h
    src/ui/ThemeTokens.h
    src/ui/PdfView.h
    src/ui/PdfGpuView.h
    src/ui/ThumbnailPanel.h
    src/ui/WinOpenDialog.h
    src/ui/ToolsPanel.h
    src/ui/SearchPanel.h
    src/ui/OcrPanel.h
    src/ui/SignaturePanel.h
    src/ui/ContinuousView.h
    src/ui/ToolBar.h
    src/ui/UiProbe.h
    src/ui/UiAutomation.h
    src/ui/ToolbarIcons.h
    src/ui/CommandRegistry.h
    src/ui/MergeDialog.h
    src/ui/ToolCatalog.h
    src/ui/ToolsSidebar.h
    src/ui/ToolRunDialog.h
    src/ui/T3Dialogs.h
    src/ui/PrinterDialog.h
    src/ui/CompareDialog.h
    src/ui/CrossCheckDialog.h
    src/ui/InfoDialog.h
    src/ui/AttachDialog.h
    src/ui/SignDialog.h
    src/ui/PrintDialog.h
    src/ui/AboutDialog.h
    src/ui/NoteInputDialog.h
    src/ui/UpdateBanner.h
    src/ui/GateDialog.h
    src/ui/TranslationPopup.h
    src/ui/NotificationBar.h
    >
)

# OcrEngine/OcrTextLayer luon compile de dialog lien ket duoc. Tesseract code
# trong OcrEngine.cpp nam sau #ifdef FELIXPDF_ENABLE_OCR; khong co thi
# available()=false + ly do. Chi trong build PDF (can PDFium).
if(NOT TORREADER_NO_PDFIUM)
    list(APPEND SOURCES src/core/OcrEngine.cpp src/core/OcrTextLayer.cpp)
    list(APPEND HEADERS src/core/OcrEngine.h src/core/OcrTextLayer.h)
endif()

# ── TR-A1: Feedback button / Clerk / form (independent of the PDF engine) ────
list(APPEND SOURCES
    src/core/FeedbackService.cpp
    src/core/FeedbackVideo.cpp
    src/ui/FeedbackSnapshot.cpp
    src/ui/FeedbackDialog.cpp
)
list(APPEND HEADERS
    src/core/FeedbackService.h
    src/core/FeedbackPk.h
    src/core/FeedbackVideo.h
    src/ui/FeedbackSnapshot.h
    src/ui/FeedbackDialog.h
)

# ── TR-TH1: deterministic page drag/drop + single PDFium page-order writer ────
if(NOT TORREADER_NO_PDFIUM)
    list(APPEND SOURCES
        src/ui/PageThumbListWidget.cpp
        src/core/PageOrderPdf.cpp
    )
    list(APPEND HEADERS
        src/ui/PageThumbListWidget.h
        src/ui/PageOrderUtil.h
        src/core/PageOrderPdf.h
    )
endif()

# ── Windows version resource (single source of truth = PROJECT_VERSION) ───────
set(TR_RESOURCE_VERSION "${PROJECT_VERSION}.0")
if(TR_EDIT_BETA)
    set(TR_RESOURCE_VERSION "${PROJECT_VERSION}-edit-beta")
endif()
configure_file(
    resources/torreader_version.h.in
    ${CMAKE_CURRENT_BINARY_DIR}/torreader_version.h
    @ONLY
)

# ── Executable ────────────────────────────────────────────────────────────────
if(WIN32)
    add_executable(TorReader WIN32
        ${SOURCES} ${HEADERS}
        $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:resources/resources.qrc>
        $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:resources/TorReader.rc>
    )
else()
    set(_EXTRA_SOURCES "")
    if(NOT TORREADER_NO_PDFIUM)
        list(APPEND _EXTRA_SOURCES resources/resources.qrc)
    endif()
    add_executable(TorReader ${SOURCES} ${HEADERS} ${_EXTRA_SOURCES})
endif()

target_compile_definitions(TorReader PRIVATE
    FELIXPDF_VERSION="${PROJECT_VERSION}"
    $<$<BOOL:${FELIXPDF_ENABLE_OCR}>:FELIXPDF_ENABLE_OCR>
    $<$<BOOL:${TORREADER_NO_PDFIUM}>:TORREADER_NO_PDFIUM>
)

if(TORREADER_STORE_BUILD)
    target_compile_definitions(TorReader PRIVATE TORREADER_STORE_BUILD)
endif()
if(TR_EDIT_BETA)
    target_compile_definitions(TorReader PRIVATE TR_EDIT_BETA=1)
endif()
# TR-BETA1 — phải đặt SAU add_executable (lỗi lần cấu hình đầu: gọi trước target).
if(TR_BETA_NO_AI)
    target_compile_definitions(TorReader PRIVATE
        TR_BETA_NO_AI
        TR_BETA_LABEL=" beta1")
endif()
# TR-AG19 mục 7 — cờ + đường include theo bản private/public
option(TORREADER_PUBLIC_RELEASE "Hide internal and unfinished tools in the public release" ON)
if(TORREADER_PUBLIC_RELEASE)
    target_compile_definitions(TorReader PRIVATE TORREADER_PUBLIC_RELEASE)
endif()

# 🔴 LƯỢT 28 (Thử B): nhúng heapType SegmentHeap qua /MANIFESTINPUT — link.exe/mt
# gộp với manifest tự sinh (asInvoker). Nhúng thẳng RT_MANIFEST #1 qua .rc bị
# CVT1100 duplicate resource (đã đo 29/09).
if(MSVC AND TORREADER_SEGHEAP)
    target_link_options(TorReader PRIVATE
        "/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/resources/TorReader.manifest")
endif()

# 🔴 0928 LƯỢT 16 — bản tr_r8.bat đổi tên exe bằng /p:TargetName=TorReader_r8, nhưng
# CMake ghim tên .pdb theo tên target (TorReader.pdb). Copy cho khớp tên exe thật để
# lần văng sau dịch được offset bằng cặp TorReader_r8.exe + TorReader_r8.pdb.
# $(TargetName)/$(OutDir) để NGUYÊN VẸN — MSBuild tự bung lúc build; build thường
# (TargetName=TorReader) thì src==dst, copy_if_different thành no-op.
if(MSVC AND CMAKE_GENERATOR MATCHES "Visual Studio")
    add_custom_command(TARGET TorReader POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_PDB_FILE:TorReader>"
            "$(OutDir)$(TargetName).pdb"
        COMMENT "Luu pdb ten theo exe (TorReader_r8.pdb)"
    )
endif()

target_include_directories(TorReader PRIVATE
    src
    ${CMAKE_CURRENT_BINARY_DIR}
    ${PDFIUM_DIR}/include
)

target_link_libraries(TorReader PRIVATE
    Qt6::Core
    Qt6::Widgets
    Qt6::Gui
    Qt6::Svg
    Qt6::Concurrent
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:Qt6::PrintSupport>
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:Qt6::OpenGL>
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:Qt6::OpenGLWidgets>
    Qt6::Network
    Qt6::Sql
    WebP::webp
    ZLIB::ZLIB
    ${TIFF_TARGET}
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:pdfium>
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:${QPDF_TARGET}>
    $<$<NOT:$<BOOL:${TORREADER_NO_PDFIUM}>>:OpenSSL::Crypto>
    $<$<BOOL:${FELIXPDF_ENABLE_OCR}>:${TESSERACT_TARGET}>
    $<$<AND:$<BOOL:${FELIXPDF_ENABLE_OCR}>,$<TARGET_EXISTS:leptonica>>:leptonica>
    $<$<BOOL:${WIN32}>:rpcrt4>
    $<$<BOOL:${WIN32}>:psapi>
    $<$<BOOL:${WIN32}>:shell32>
    $<$<BOOL:${WIN32}>:ole32>
    $<$<BOOL:${WIN32}>:uuid>
    $<$<BOOL:${WIN32}>:gdi32>
    $<$<BOOL:${WIN32}>:advapi32>
)

# TR-A1: ship the public-only runtime config next to the exe (portable package).
add_custom_command(TARGET TorReader POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/feedback.conf"
        "$<TARGET_FILE_DIR:TorReader>/feedback.conf"
    COMMENT "TR-A1: copy feedback.conf beside TorReader.exe"
)

# Keep the engine static for tests and inside the optional UI module. The app
# links only the small Qt host adapter; gate-off must not load editing code.
if(NOT TORREADER_NO_PDFIUM)
    set(TR_EDIT_LICENSE_PUBLIC_KEY_HEX "" CACHE STRING "Trusted Ed25519 Pro license public key (64 hex digits)")
    if(NOT TR_EDIT_LICENSE_PUBLIC_KEY_HEX STREQUAL "")
        string(LENGTH "${TR_EDIT_LICENSE_PUBLIC_KEY_HEX}" _edit_key_length)
        if(NOT _edit_key_length EQUAL 64 OR NOT TR_EDIT_LICENSE_PUBLIC_KEY_HEX MATCHES "^[0-9A-Fa-f]+$")
            message(FATAL_ERROR "TR_EDIT_LICENSE_PUBLIC_KEY_HEX must contain exactly 64 hex digits")
        endif()
    endif()
    add_library(tr_edit_license STATIC src/edit/EditLicense.cpp)
    target_include_directories(tr_edit_license PUBLIC src)
    target_compile_definitions(tr_edit_license PRIVATE TR_EDIT_LICENSE_PUBLIC_KEY_HEX="${TR_EDIT_LICENSE_PUBLIC_KEY_HEX}")
    target_link_libraries(tr_edit_license PUBLIC Qt6::Core PRIVATE OpenSSL::Crypto)
    target_link_libraries(TorReader PRIVATE tr_edit_license)
    find_package(harfbuzz CONFIG REQUIRED)
    # Distribution packages use harfbuzz::subset; vcpkg uses harfbuzz-subset.
    if(NOT TARGET harfbuzz::harfbuzz-subset AND TARGET harfbuzz::subset)
        add_library(harfbuzz::harfbuzz-subset ALIAS harfbuzz::subset)
    endif()
    find_package(Clipper2 CONFIG REQUIRED)
    add_library(tr_edit STATIC src/edit/PdfContentEdit.cpp src/edit/EditSelection.cpp
        src/edit/EditVectorContent.cpp src/edit/EditText.cpp src/edit/EditPageEffects.cpp src/edit/EditRedact.cpp)
    target_include_directories(tr_edit PUBLIC src)
    target_link_libraries(tr_edit PUBLIC Qt6::Core Qt6::Gui PRIVATE pdfium ${QPDF_TARGET}
        harfbuzz::harfbuzz harfbuzz::harfbuzz-subset ZLIB::ZLIB Clipper2::Clipper2)
    add_library(tr_edit_ui STATIC src/edit/EditSelectionUi.cpp src/edit/EditE18Evidence.cpp
        src/edit/EditFixEvidence.cpp src/edit/EditBetaEvidence.cpp)
    target_include_directories(tr_edit_ui PUBLIC src)
    target_link_libraries(tr_edit_ui PUBLIC tr_edit Qt6::Widgets PRIVATE Qt6::Concurrent pdfium)
    add_library(tr_edit_module MODULE src/edit/EditSelectionModule.cpp)
    target_link_libraries(tr_edit_module PRIVATE tr_edit_ui pdfium)
    set_target_properties(tr_edit_module PROPERTIES PREFIX ""
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    if(WIN32)
        target_compile_definitions(tr_edit PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    endif()
    target_sources(TorReader PRIVATE src/ui/MainWindowEdit.cpp)
    add_dependencies(TorReader tr_edit_module)
endif()

# ── Tests (optional, -DBUILD_TESTS=ON) ────────────────────────────────────────
# TR-TH1: the page drag/drop regression test MUST run headless. The platform is
# pinned to "offscreen" both here (CTest ENVIRONMENT) and in the test's main(),
# so no window can ever appear on the owner's desktop.
if(BUILD_TESTS)
    enable_testing()
    find_package(Qt6 REQUIRED COMPONENTS Test)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME tr_license COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestLicenseAudit.py")
    set_tests_properties(tr_license PROPERTIES TIMEOUT 30)
    add_test(NAME tr_edit_offline_namespace COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestOfflineNamespace.py")
    set_tests_properties(tr_edit_offline_namespace PROPERTIES TIMEOUT 30)
    add_test(NAME tr_edit_offline_sources COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestOfflineSources.py")
    set_tests_properties(tr_edit_offline_sources PROPERTIES TIMEOUT 30)

    # Core tests stay independent of TorReader/main; L1 UI uses an offscreen host.
    if(NOT TORREADER_NO_PDFIUM)

        add_executable(TestEditL0
            tests/edit/TestEditL0.cpp
            tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditL0 PRIVATE tests)
        target_link_libraries(TestEditL0 PRIVATE
            tr_edit Qt6::Test pdfium ${QPDF_TARGET})
        add_executable(TestEditRedact tests/edit/TestEditRedact.cpp src/core/PdfRedact.cpp)
        target_link_libraries(TestEditRedact PRIVATE tr_edit Qt6::Test pdfium ${QPDF_TARGET})
        add_dependencies(TestEditRedact tr_edit_module)
        add_executable(TestRedactUi tests/edit/TestRedactUi.cpp)
        target_include_directories(TestRedactUi PRIVATE src)
        target_link_libraries(TestRedactUi PRIVATE Qt6::Core Qt6::Gui Qt6::Test)
        if(WIN32)
            target_link_libraries(TestRedactUi PRIVATE ole32)
        endif()
        add_test(NAME tr_edit_redact_ui COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestRedactUi>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_redact_ui.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_redact_ui PROPERTIES TIMEOUT 30
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        if(TR_EDIT_BETA)
            add_dependencies(TestRedactUi TorReader)
            # Allow the expanded fixture matrix, 240-operation history and
            # optional real scan104 row; each child keeps its own deadline.
            set_tests_properties(tr_edit_redact_ui PROPERTIES TIMEOUT 600
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen;TR_REDACT_APP_EXE=$<TARGET_FILE:TorReader>")
        endif()
        add_test(NAME tr_redact COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditRedact>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_redact.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_redact PROPERTIES TIMEOUT 120)
        if(TR_EDIT_RUN_EDGE_TESTS)
            set(TR_REDACT_EDGE_CASES
                preservesThinStrokePixelsAfterCut:diagonal
                preservesThinStrokePixelsAfterCut:closed
                preservesThinStrokePixelsAfterCut:round-diagonal
                preservesThinStrokePixelsAfterCut:round-closed
                preservesThinStrokePixelsAfterCut:triangulated-fill
                preservesThinStrokePixelsAfterCut:integer-diagonal
                preservesThinStrokePixelsAfterCut:integer-round-diagonal
                preservesAxisStrokePaintAfterCut:vertical
                preservesAxisStrokePaintAfterCut:reverse-vertical
                preservesAxisStrokePaintAfterCut:vertical-interior-below
                preservesAxisStrokePaintAfterCut:vertical-interior-above
                preservesAxisStrokePaintAfterCut:compound-below
                preservesAxisStrokePaintAfterCut:compound-above
                preservesFillCoverageAtFractionalCut:nonzero-below
                preservesFillCoverageAtFractionalCut:nonzero-above
                preservesFillCoverageAtFractionalCut:even-odd-below
                preservesFillCoverageAtFractionalCut:even-odd-above
                preservesFillCoverageAtFractionalCut:nonzero-dash-gap-below
                preservesFillCoverageAtFractionalCut:nonzero-dash-gap-above
                preservesFillCoverageAtFractionalCut:even-odd-dash-gap-below
                preservesFillCoverageAtFractionalCut:even-odd-dash-gap-above
                preservesFillCoverageAtFractionalCut:stroke-outline-open-below
                preservesFillCoverageAtFractionalCut:stroke-outline-open-above
                preservesFillCoverageAtFractionalCut:stroke-outline-closed-below
                preservesFillCoverageAtFractionalCut:stroke-outline-closed-above
                preservesStrokeMiterLimitAfterCut:bevel-at-limit-4
                preservesStrokeMiterLimitAfterCut:miter-at-limit-5
                preservesStrokeMiterLimitAfterCut:default-limit-10)
            string(JOIN "," TR_REDACT_EDGE_CASES_ARGUMENT ${TR_REDACT_EDGE_CASES})
            add_test(NAME tr_redact_edge COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditRedact>"
                "-DTEST_CASES=${TR_REDACT_EDGE_CASES_ARGUMENT}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_redact_edge.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_redact_edge PROPERTIES TIMEOUT 120
                LABELS "edge;heavy" ENVIRONMENT "TR_REDACT_EDGE_TESTS=1")
        endif()
        if(WIN32)
            target_compile_definitions(tr_edit PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            target_compile_definitions(TestEditL0 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            # Dynamic, per-program WFP filters do not change the owner's
            # firewall profiles and are removed by Windows when this exits.
            add_executable(TestEditOffline tests/edit/TestEditOffline.cpp)
            target_compile_definitions(TestEditOffline PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            target_link_libraries(TestEditOffline PRIVATE Qt6::Core fwpuclnt rpcrt4)
            add_dependencies(TestEditL0 TestEditOffline)
        endif()
        add_executable(TestEditGate tests/edit/TestEditGate.cpp)
        target_include_directories(TestEditGate PRIVATE src)
        target_link_libraries(TestEditGate PRIVATE tr_edit_license Qt6::Core Qt6::Test)
        add_dependencies(TestEditL0 TestEditGate)
        add_executable(TestEditBetaGate tests/edit/TestEditGate.cpp)
        target_include_directories(TestEditBetaGate PRIVATE src)
        target_compile_definitions(TestEditBetaGate PRIVATE TR_EDIT_BETA=1)
        target_link_libraries(TestEditBetaGate PRIVATE Qt6::Core Qt6::Test)
        # The RFC 8032 key is trusted only by this isolated test executable.
        add_executable(TestEditProGate tests/edit/TestEditProGate.cpp src/edit/EditLicense.cpp resources/resources.qrc)
        target_include_directories(TestEditProGate PRIVATE src)
        target_compile_definitions(TestEditProGate PRIVATE
            TR_EDIT_LICENSE_PUBLIC_KEY_HEX="d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")
        target_link_libraries(TestEditProGate PRIVATE Qt6::Core Qt6::Widgets Qt6::Test OpenSSL::Crypto)
        add_dependencies(TestEditProGate tr_edit_module)
        add_test(NAME tr_edit_l6_pro_gate COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditProGate>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l6_pro_gate.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_l6_pro_gate PROPERTIES TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_executable(TestEditEvidencePixels tests/edit/TestEditEvidencePixels.cpp)
        target_include_directories(TestEditEvidencePixels PRIVATE src)
        target_link_libraries(TestEditEvidencePixels PRIVATE Qt6::Gui Qt6::Test)
        if(WIN32)
            target_compile_definitions(TestEditEvidencePixels PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_test(NAME tr_edit_evidence_pixels COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditEvidencePixels>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_evidence_pixels.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_evidence_pixels PROPERTIES TIMEOUT 30
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        add_executable(TestEditGlCapture tests/edit/TestEditGlCapture.cpp)
        target_include_directories(TestEditGlCapture PRIVATE src)
        target_link_libraries(TestEditGlCapture PRIVATE Qt6::OpenGLWidgets Qt6::Test)
        if(WIN32)
            target_compile_definitions(TestEditGlCapture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_test(NAME tr_edit_gl_capture COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditGlCapture>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_gl_capture.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_gl_capture PROPERTIES TIMEOUT 60
            SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        add_executable(TestEditSharpDirty tests/edit/TestEditSharpDirty.cpp)
        target_include_directories(TestEditSharpDirty PRIVATE src)
        target_link_libraries(TestEditSharpDirty PRIVATE Qt6::Gui Qt6::Test)
        add_test(NAME tr_edit_sharp_dirty COMMAND TestEditSharpDirty)
        set_tests_properties(tr_edit_sharp_dirty PROPERTIES TIMEOUT 60
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        # E6 (DE 16/12 muc 2 / UI): hinh hoc vung patch -> viewport (ham thuan, khong can GUI that).
        add_executable(TestEditViewRect tests/edit/TestEditViewRect.cpp)
        target_include_directories(TestEditViewRect PRIVATE src)
        target_link_libraries(TestEditViewRect PRIVATE Qt6::Gui Qt6::Test)
        add_test(NAME tr_edit_view_rect COMMAND TestEditViewRect)
        set_tests_properties(tr_edit_view_rect PROPERTIES TIMEOUT 60
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        # E6 (DE 16/12 muc 2): dieu kien dan patch vao anh nen cua trang (khop tuyet doi luoi pixel) — ham thuan.
        add_executable(TestEditPatchFit tests/edit/TestEditPatchFit.cpp)
        target_include_directories(TestEditPatchFit PRIVATE src)
        target_link_libraries(TestEditPatchFit PRIVATE Qt6::Gui Qt6::Test)
        add_test(NAME tr_edit_patch_fit COMMAND TestEditPatchFit)
        # E6 (DE 16/12 muc 1): bong trang cache (blit) phai khop ve truc tiep (|d|<=4/kenh, 0 px > 8).
        add_executable(TestEditShadowParity tests/edit/TestEditShadowParity.cpp)
        target_include_directories(TestEditShadowParity PRIVATE src)
        target_link_libraries(TestEditShadowParity PRIVATE Qt6::Gui Qt6::Test)
        add_test(NAME tr_edit_shadow_parity COMMAND TestEditShadowParity)
        set_tests_properties(tr_edit_shadow_parity PROPERTIES TIMEOUT 60
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        set_tests_properties(tr_edit_patch_fit PROPERTIES TIMEOUT 60
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        add_executable(TestEditSharpRegion tests/edit/TestEditSharpRegion.cpp)
        target_include_directories(TestEditSharpRegion PRIVATE src)
        target_link_libraries(TestEditSharpRegion PRIVATE Qt6::Gui Qt6::Test pdfium)
        if(WIN32)
            target_compile_definitions(TestEditSharpRegion PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_test(NAME tr_edit_sharp_region COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditSharpRegion>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_sharp_region.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_sharp_region PROPERTIES TIMEOUT 60
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        add_executable(TestEditL1 tests/edit/TestEditL1.cpp tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditL1 PRIVATE tests)
        target_link_libraries(TestEditL1 PRIVATE tr_edit Qt6::Test pdfium ${QPDF_TARGET})
        add_dependencies(TestEditL1 tr_edit_module)
        add_executable(TestEditL2 tests/edit/TestEditL2.cpp tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditL2 PRIVATE tests)
        target_link_libraries(TestEditL2 PRIVATE tr_edit Qt6::Test pdfium ${QPDF_TARGET})
        add_executable(TestEditFallbackFonts tests/edit/TestEditFallbackFonts.cpp tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditFallbackFonts PRIVATE tests)
        target_compile_definitions(TestEditFallbackFonts PRIVATE
            "TR_EDIT_VIETNAMESE_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/fonts/BeVietnamPro-400.ttf\"")
        target_link_libraries(TestEditFallbackFonts PRIVATE tr_edit Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(TestEditFallbackFonts PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        foreach(encoding standard winansi differences large-text gs-font nested-form unchanged)
            foreach(mode new inc)
                add_test(NAME tr_edit_fallbackFont_${encoding}_${mode} COMMAND ${CMAKE_COMMAND}
                    "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditFallbackFonts>"
                    "-DTEST_CASE=saveReopen:${encoding}-${mode}"
                    "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_fallbackFont_${encoding}_${mode}.txt"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
                set_tests_properties(tr_edit_fallbackFont_${encoding}_${mode} PROPERTIES TIMEOUT 120
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:C:/vcpkg/installed/x64-windows/bin")
            endforeach()
        endforeach()
        add_executable(TestEditL3 tests/edit/TestEditL3.cpp tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditL3 PRIVATE tests)
        target_compile_definitions(TestEditL3 PRIVATE
            "TR_EDIT_VIETNAMESE_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/fonts/BeVietnamPro-400.ttf\"")
        if(WIN32)
            target_compile_definitions(TestEditL3 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        target_link_libraries(TestEditL3 PRIVATE tr_edit Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            add_test(NAME tr_edit_l3_textPreparationKeepsScheduling COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3>"
                "-DTEST_CASE=textPreparationKeepsScheduling"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_textPreparationKeepsScheduling.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_l3_textPreparationKeepsScheduling PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:C:/vcpkg/installed/x64-windows/bin")
        endif()
        add_executable(TestEditL6 tests/edit/TestEditL6.cpp tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditL6 PRIVATE tests)
        target_compile_definitions(TestEditL6 PRIVATE
            "TR_EDIT_VIETNAMESE_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/fonts/BeVietnamPro-400.ttf\"")
        target_link_libraries(TestEditL6 PRIVATE tr_edit Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(TestEditL6 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_test(NAME tr_edit_l6_watermark COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL6>"
            "-DTEST_CASE=watermarkLifecycle"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l6_watermark.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_l6_watermark PROPERTIES TIMEOUT 120
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        foreach(l6_feature header_footer bates)
            add_test(NAME tr_edit_l6_${l6_feature} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL6>"
                "-DTEST_CASE=${l6_feature}Lifecycle"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l6_${l6_feature}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_l6_${l6_feature} PROPERTIES TIMEOUT 120
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endforeach()
        add_executable(TestEditL6Ui tests/edit/TestEditL6Ui.cpp tests/edit_fixtures/EditFixtures.cpp resources/resources.qrc)
        target_include_directories(TestEditL6Ui PRIVATE tests)
        target_link_libraries(TestEditL6Ui PRIVATE tr_edit_ui Qt6::Widgets Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(TestEditL6Ui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_dependencies(TestEditL6Ui tr_edit_module)
        add_test(NAME tr_edit_l6_unsaved_close COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL6Ui>"
            "-DTEST_CASE=closeWithUnsavedChanges"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l6_unsaved_close.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_l6_unsaved_close PROPERTIES TIMEOUT 180
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_test(NAME tr_edit_l6_watermark_ui COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL6Ui>"
            "-DTEST_CASE=watermarkUi"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l6_watermark_ui.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_l6_watermark_ui PROPERTIES TIMEOUT 120
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        # Exercise the production PDF widgets, including their mouse handlers.
        add_executable(TestEditCursor
            tests/edit/TestEditCursor.cpp tests/edit_fixtures/EditFixtures.cpp tests/edit_fixtures/ArchitecturalDrawing.cpp
            src/ui/PdfGpuView.cpp src/ui/ContinuousView.cpp src/ui/BrandTheme.cpp
            src/core/PdfDocument.cpp src/core/PdfRenderer.cpp src/core/PdfViewRotate.cpp
            src/core/PageCache.cpp src/core/TileCacheFile.cpp src/core/TextSelection.cpp
            src/core/PdfLinks.cpp src/core/VectorLayer.cpp src/core/VectorCacheFile.cpp
            src/core/VectorGpuRenderer.cpp src/core/ForeignAnnotLayer.cpp
            src/core/GeomSimplify.cpp src/core/EarlyOpen.cpp src/core/EarlyPreview.cpp
            src/core/OcrTextLayer.cpp src/annotations/AnnotationManager.cpp
            src/core/AtomicFileReplace.cpp
            resources/resources.qrc)
        target_include_directories(TestEditCursor PRIVATE src tests)
        target_link_libraries(TestEditCursor PRIVATE tr_edit_ui Qt6::Test Qt6::Widgets
            Qt6::OpenGLWidgets Qt6::Svg Qt6::Concurrent pdfium ${QPDF_TARGET})
        if(WIN32)
            # PageCache.cpp dung dbghelp (trCallerStackNames, TR_LOAD_STACK): can link khi test nay link tr_edit_ui.
            target_link_libraries(TestEditCursor PRIVATE dbghelp)
            target_compile_definitions(TestEditCursor PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_dependencies(TestEditCursor tr_edit_module)
        foreach(cursor_case shapeFor defaultPan markupHover editToggle panRelease cancelDrawing markupToolStaysAfterStroke continuousZoomAfterLazyRestyleShowsNewColour pinnedHolderPageSurvivesRenderCycle continuousViewZoomAfterLazyRestyleShowsRed)
            add_test(NAME tr_edit_cursor_${cursor_case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditCursor>"
                "-DTEST_CASE=${cursor_case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_cursor_${cursor_case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_cursor_${cursor_case} PROPERTIES TIMEOUT 60
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        endforeach()
        # BETA-108: ca do thoi gian chay moi ca trong tien trinh rieng (khong nhieu tu ca khac).
        foreach(case continuousA1ClickDeleteDragUndo continuousEditActivateReadyA1 continuousHoverFrameTime continuousDragTextMovesOnce continuousDeleteTextRealPath continuousDeleteTextA1Heavy)
            add_test(NAME tr_edit_perf_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditCursor>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_perf_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_perf_${case} PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        endforeach()
        foreach(case publishesCompleteOpen downsampledImageScale zoomedHeaderPixels addTextPreviewGeometry addTextPreviewBudget pdfiumTasksProgressUnderCpuLoad)
            add_test(NAME tr_edit_open_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditCursor>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_open_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_open_${case} PROPERTIES TIMEOUT 60
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        endforeach()
        add_test(NAME tr_edit_redact_renderLayers COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditCursor>"
            "-DTEST_CASE=overlappingPageLayers"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_redact_renderLayers.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_redact_renderLayers PROPERTIES TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_test(NAME tr_edit_redact_cancelLayers COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditCursor>"
            "-DTEST_CASE=cancelsPageLayersWhileWaiting"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_redact_cancelLayers.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_redact_cancelLayers PROPERTIES TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_test(NAME tr_edit_redact_cancelVectorSlices COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditCursor>"
            "-DTEST_CASE=cancelsVectorLayerBetweenPdfiumSlices"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_redact_cancelVectorSlices.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_redact_cancelVectorSlices PROPERTIES TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_executable(TestRedactViewportReadiness tests/edit/TestRedactViewportReadiness.cpp)
        target_include_directories(TestRedactViewportReadiness PRIVATE src)
        target_link_libraries(TestRedactViewportReadiness PRIVATE Qt6::Core Qt6::Test)
        add_test(NAME tr_edit_redact_viewportReadiness COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestRedactViewportReadiness>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_redact_viewportReadiness.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_redact_viewportReadiness PROPERTIES TIMEOUT 30
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_executable(RunEditQpdfCheck tests/edit/RunEditQpdfCheck.cpp)
        set_target_properties(RunEditQpdfCheck PROPERTIES AUTOMOC OFF AUTOUIC OFF AUTORCC OFF)
        target_link_libraries(RunEditQpdfCheck PRIVATE ${QPDF_TARGET})
        add_executable(RunEditHardFuzz
            tests/edit/RunEditHardFuzz.cpp
            tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(RunEditHardFuzz PRIVATE tests)
        target_compile_definitions(RunEditHardFuzz PRIVATE
            "TR_EDIT_VIETNAMESE_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/fonts/BeVietnamPro-400.ttf\"")
        target_link_libraries(RunEditHardFuzz PRIVATE tr_edit Qt6::Gui pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(RunEditHardFuzz PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        if(WIN32)
            target_compile_definitions(TestEditL2 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        foreach(case batchProperties dragSelection1000Fps transforms copyPasteResources inlineImageResources textSubset ocg randomUndo atomicValidation tokenFilter mixedTransforms heavyVector heavyBatchProperties heavyDragSelection1000Fps clippingState textState textPositioning textTransformPrecision)
            add_test(NAME tr_edit_l2_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL2>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l2_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_l2_${case} PROPERTIES TIMEOUT 300
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endforeach()
        foreach(case textEditAndAdd originalFont inMemoryReplaceTextTail addTextEqualLengthInMemory deleteSeedThenReadReplacement undoReinsertKeepsZAfterHiddenShape textLayers combiningMarksReedit nativeSplitLine actualTextEncoding saveFilenameLifetime heavyTextSave heavyTextSaveNewFile heavyTextSaveAfterUndo)
            add_test(NAME tr_edit_l3_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_l3_${case} PROPERTIES TIMEOUT 1800
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:C:/vcpkg/installed/x64-windows/bin")
        endforeach()
        set_tests_properties(tr_edit_l3_heavyTextSave tr_edit_l3_heavyTextSaveNewFile tr_edit_l3_heavyTextSaveAfterUndo PROPERTIES
            SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP")
        set_tests_properties(tr_edit_l2_heavyVector tr_edit_l2_heavyBatchProperties tr_edit_l2_heavyDragSelection1000Fps PROPERTIES TIMEOUT 1800
            SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP")
        # Qt 6.10 distributions provide the private headers as a separate package.
        if(NOT TARGET Qt6::CorePrivate)
            find_package(Qt6 REQUIRED COMPONENTS CorePrivate)
        endif()
        add_executable(TestEditL1Ui tests/edit/TestEditL1Ui.cpp)
        target_include_directories(TestEditL1Ui PRIVATE src)
        target_link_libraries(TestEditL1Ui PRIVATE tr_edit_ui Qt6::Widgets Qt6::Test Qt6::CorePrivate pdfium)
        add_dependencies(TestEditL1Ui tr_edit_module)
        add_executable(TestEditL2Ui tests/edit/TestEditL2Ui.cpp tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditL2Ui PRIVATE tests)
        target_compile_definitions(TestEditL2Ui PRIVATE
            "TR_EDIT_VIETNAMESE_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/fonts/BeVietnamPro-400.ttf\"")
        add_test(NAME tr_edit_l2_ui_drawingActions COMMAND TestEditL2Ui drawingActions)
        set_tests_properties(tr_edit_l2_ui_drawingActions PROPERTIES TIMEOUT 90
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:C:/vcpkg/installed/x64-windows/bin")
        target_link_libraries(TestEditL2Ui PRIVATE tr_edit_ui Qt6::Widgets Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(TestEditL2Ui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_dependencies(TestEditL2Ui tr_edit_module)
        add_executable(TestEditPermissions tests/edit/TestEditPermissions.cpp tests/edit_fixtures/EditFixtures.cpp)
        target_include_directories(TestEditPermissions PRIVATE tests)
        target_link_libraries(TestEditPermissions PRIVATE tr_edit tr_edit_ui Qt6::Widgets Qt6::Test pdfium ${QPDF_TARGET})
        target_compile_definitions(TestEditPermissions PRIVATE
            "TR_EDIT_VIETNAMESE_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/fonts/BeVietnamPro-400.ttf\"")
        if(WIN32)
            target_compile_definitions(TestEditPermissions PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_dependencies(TestEditPermissions tr_edit_module)
        foreach(case deniedEngine allowedModifyWithoutAnnotations authorizedSave deniedEntryAndOwnerAuthentication)
            add_test(NAME tr_edit_permissions_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditPermissions>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_permissions_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_permissions_${case} PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        endforeach()
        add_executable(TestEditL3Ui tests/edit/TestEditL3Ui.cpp tests/edit_fixtures/EditFixtures.cpp
            tests/edit_fixtures/ArchitecturalDrawing.cpp)
        target_include_directories(TestEditL3Ui PRIVATE tests)
        target_link_libraries(TestEditL3Ui PRIVATE tr_edit_ui Qt6::Widgets Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_link_libraries(TestEditL3Ui PRIVATE dbghelp)
        endif()
        target_compile_definitions(TestEditL3Ui PRIVATE
            "TR_EDIT_VIETNAMESE_FONT=\"${CMAKE_CURRENT_SOURCE_DIR}/resources/brand/fonts/BeVietnamPro-400.ttf\"")
        if(WIN32)
            target_compile_definitions(TestEditL3Ui PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_dependencies(TestEditL3Ui tr_edit_module)
        add_executable(TestEditToolbar tests/edit/TestEditToolbar.cpp
            tests/edit_fixtures/EditFixtures.cpp src/ui/BrandTheme.cpp resources/resources.qrc)
        target_include_directories(TestEditToolbar PRIVATE tests)
        target_link_libraries(TestEditToolbar PRIVATE tr_edit_ui Qt6::Widgets Qt6::Svg Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(TestEditToolbar PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_dependencies(TestEditToolbar tr_edit_module)
        add_executable(TestToolRunDialog
            tests/TestToolRunDialog.cpp
            src/core/PdfToolKit.cpp
            src/ui/ToolCatalog.cpp
            src/ui/ToolRunDialog.cpp
            src/ui/BrandTheme.cpp)
        target_include_directories(TestToolRunDialog PRIVATE src)
        target_link_libraries(TestToolRunDialog PRIVATE
            Qt6::Widgets Qt6::Concurrent Qt6::Svg Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(TestToolRunDialog PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            add_custom_command(TARGET TestToolRunDialog POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:pdfium>" "$<TARGET_FILE_DIR:TestToolRunDialog>"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:${QPDF_TARGET}>" "$<TARGET_FILE_DIR:TestToolRunDialog>")
        endif()
        foreach(case protectDialogUsesDisplayLabel removePasswordRejectsUnencryptedPdf removePasswordUsesEnteredPassword splitRangesRejectsOutOfRangePages)
            add_test(NAME tr_tools_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestToolRunDialog>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_tools_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_tools_${case} PROPERTIES TIMEOUT 60
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        endforeach()
        add_executable(TestPrintDialogLifecycle
            tests/edit/TestPrintDialogLifecycle.cpp
            src/ui/PrintDialog.cpp
            src/core/PdfPrinter.cpp
            src/ui/PrintDialog.h
            src/core/PdfPrinter.h)
        target_include_directories(TestPrintDialogLifecycle PRIVATE src)
        target_link_libraries(TestPrintDialogLifecycle PRIVATE
            Qt6::Widgets Qt6::PrintSupport Qt6::Concurrent Qt6::Test pdfium)
        if(WIN32)
            target_compile_definitions(TestPrintDialogLifecycle PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            add_custom_command(TARGET TestPrintDialogLifecycle POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:pdfium>" "$<TARGET_FILE_DIR:TestPrintDialogLifecycle>")
        endif()
        add_test(NAME tr_loi18_printerCreatedOnGuiThread COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestPrintDialogLifecycle>"
            "-DTEST_CASE=printerIsCreatedOnGuiThread"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_loi18_printerCreatedOnGuiThread.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_loi18_printerCreatedOnGuiThread PROPERTIES TIMEOUT 60
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        foreach(case iconPixelsAtDeviceScales iconsAndAccessibility groupOrderAndIdle responsiveGeometry unavailableCommandsStayPut saveModesThroughMenu contextMenuCommands visibleEntryAction betaCaptureReadiness firstUseHintIsDismissible)
            add_test(NAME tr_edit_ui_toolbar_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditToolbar>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_ui_toolbar_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_ui_toolbar_${case} PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        endforeach()
        foreach(case commands dragFrames documentSessions documentClose saveOriginalHistory saveFileWorkAllowsPdfium documentLifetimeEndsDuringSave destinationLocksDuringSave signaturePromptDoesNotReenter signatureEditPromptKeepsSource)
            add_test(NAME tr_edit_l2_ui_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL2Ui>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l2_ui_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_l2_ui_${case} PROPERTIES TIMEOUT 120
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        endforeach()
        add_test(NAME tr_edit_l3_ui_textEditing COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3Ui>"
            "-DTEST_CASE=textEditingActions"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_ui_textEditing.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        add_test(NAME tr_edit_l3_ui_heavyTextEditing COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3Ui>"
            "-DTEST_CASE=heavyTextEditing"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_ui_heavyTextEditing.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        add_test(NAME tr_edit_l3_vietnameseReference COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3Ui>"
            "-DTEST_CASE=vietnameseReference"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_vietnameseReference.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        add_test(NAME tr_edit_l3_combiningMarks COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3Ui>"
            "-DTEST_CASE=combiningMarks"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_combiningMarks.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        add_test(NAME tr_edit_l3_e18Recording COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3Ui>"
            "-DTEST_CASE=e18Recording"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_e18Recording.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        add_test(NAME tr_edit_l3_drawingDemoRecording COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL3Ui>"
            "-DTEST_CASE=drawingDemoRecording"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l3_drawingDemoRecording.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_l3_ui_textEditing tr_edit_l3_ui_heavyTextEditing tr_edit_l3_vietnameseReference tr_edit_l3_combiningMarks tr_edit_l3_e18Recording tr_edit_l3_drawingDemoRecording PROPERTIES TIMEOUT 120
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        set_tests_properties(tr_edit_l3_ui_heavyTextEditing PROPERTIES TIMEOUT 300
            SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP")
        find_package(Python3 COMPONENTS Interpreter QUIET)
        if(Python3_Interpreter_FOUND)
            set(TR_EDIT_STARTUP_DISPATCH "${CMAKE_CURRENT_BINARY_DIR}/EditStartupDispatch.inc")
            add_custom_command(OUTPUT "${TR_EDIT_STARTUP_DISPATCH}"
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/ExtractStartupDispatch.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/PdfRenderer.cpp"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp" "${TR_EDIT_STARTUP_DISPATCH}"
                DEPENDS src/core/PdfRenderer.cpp src/main.cpp tests/edit/ExtractStartupDispatch.py VERBATIM)
            add_executable(TestEditStartupDispatch tests/edit/TestEditStartupDispatch.cpp
                "${TR_EDIT_STARTUP_DISPATCH}")
            target_include_directories(TestEditStartupDispatch PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" src)
            target_compile_definitions(TestEditStartupDispatch PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            target_link_libraries(TestEditStartupDispatch PRIVATE Qt6::Core Qt6::Gui Qt6::Concurrent Qt6::Test)
            add_test(NAME tr_edit_startup_dispatch COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditStartupDispatch>"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_startup_dispatch.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_startup_dispatch PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
            set(TR_EDIT_STARTUP_GL "${CMAKE_CURRENT_BINARY_DIR}/EditStartupGl.inc")
            add_custom_command(OUTPUT "${TR_EDIT_STARTUP_GL}"
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/ExtractStartupGl.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/PdfGpuView.cpp" "${TR_EDIT_STARTUP_GL}"
                DEPENDS src/ui/PdfGpuView.cpp tests/edit/ExtractStartupGl.py VERBATIM)
            add_executable(TestEditStartupDiagnostics tests/edit/TestEditStartupDiagnostics.cpp
                "${TR_EDIT_STARTUP_GL}")
            target_include_directories(TestEditStartupDiagnostics PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" src)
            target_compile_definitions(TestEditStartupDiagnostics PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            target_link_libraries(TestEditStartupDiagnostics PRIVATE Qt6::Core Qt6::Gui Qt6::Test)
            add_test(NAME tr_edit_startup_diagnostics COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditStartupDiagnostics>"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_startup_diagnostics.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_startup_diagnostics PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
            set(TR_EDIT_THUMB_WORKERS "${CMAKE_CURRENT_BINARY_DIR}/EditThumbnailWorkers.inc")
            add_custom_command(OUTPUT "${TR_EDIT_THUMB_WORKERS}"
                COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/ExtractThumbnailWorkers.py"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/ThumbnailPanel.cpp"
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/ThumbnailPanel.h" "${TR_EDIT_THUMB_WORKERS}"
                    --content-sizes "${CMAKE_CURRENT_SOURCE_DIR}/src/core/ThumbnailRenderPool.cpp"
                DEPENDS src/ui/ThumbnailPanel.cpp src/ui/ThumbnailPanel.h
                    src/core/ThumbnailRenderPool.cpp
                    tests/edit/ExtractThumbnailWorkers.py VERBATIM)
            add_executable(TestEditThumbnailWorkers tests/edit/TestEditThumbnailWorkers.cpp
                "${TR_EDIT_THUMB_WORKERS}")
            target_include_directories(TestEditThumbnailWorkers PRIVATE
                "${CMAKE_CURRENT_BINARY_DIR}" src "${PDFIUM_DIR}/include")
            target_link_libraries(TestEditThumbnailWorkers PRIVATE Qt6::Core Qt6::Concurrent Qt6::Test ${QPDF_TARGET})
            if(WIN32)
                target_compile_definitions(TestEditThumbnailWorkers PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            endif()
            add_test(NAME tr_edit_thumbnail_worker_lifetime COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditThumbnailWorkers>"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_thumbnail_worker_lifetime.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_thumbnail_worker_lifetime PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
            set(TR_EDIT_H4_CORPUS "D:/mk_win/_chung/corpus_edit" CACHE PATH
                "Generated corpus used by the deterministic H4 preparation regression")
            add_test(NAME tr_edit_h4_seed1204_saveReopen COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditHardFuzzRegression.py"
                --runner "$<TARGET_FILE:RunEditHardFuzz>"
                --corpus-dir "${TR_EDIT_H4_CORPUS}"
                --report "${CMAKE_BINARY_DIR}/tr_edit_h4_seed1204_saveReopen.json")
            set_tests_properties(tr_edit_h4_seed1204_saveReopen PROPERTIES
                TIMEOUT 360 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
            add_test(NAME tr_edit_evidence_offscreen COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestEditOffscreen.py")
            set_tests_properties(tr_edit_evidence_offscreen PROPERTIES TIMEOUT 30)
            add_test(NAME tr_edit_offscreen_notices COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestEditOffscreenNotices.py")
            set_tests_properties(tr_edit_offscreen_notices PROPERTIES TIMEOUT 30)
            if(WIN32)
                set(TR_EDIT_CRASH_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/EditCrashHandler.inc")
                add_custom_command(OUTPUT "${TR_EDIT_CRASH_FIXTURE}"
                    COMMAND "${Python3_EXECUTABLE}" -B
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/ExtractCrashHandler.py"
                        "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp" "${TR_EDIT_CRASH_FIXTURE}"
                    DEPENDS src/main.cpp tests/edit/ExtractCrashHandler.py VERBATIM)
                add_executable(TestEditCrashDiagnostics tests/edit/TestEditCrashDiagnostics.cpp
                    "${TR_EDIT_CRASH_FIXTURE}")
                target_include_directories(TestEditCrashDiagnostics PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
                target_compile_definitions(TestEditCrashDiagnostics PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
                target_link_libraries(TestEditCrashDiagnostics PRIVATE Qt6::Core Qt6::Test dbghelp)
                add_test(NAME tr_edit_crash_diagnostics COMMAND ${CMAKE_COMMAND}
                    "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditCrashDiagnostics>"
                    "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_crash_diagnostics.txt"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
                set_tests_properties(tr_edit_crash_diagnostics PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
                add_test(NAME tr_edit_settings_guard COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestEditSettings.py")
                set_tests_properties(tr_edit_settings_guard PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
                add_test(NAME tr_edit_startup_deadline COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestEditStartupDeadline.py")
                set_tests_properties(tr_edit_startup_deadline PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE)
                add_test(NAME tr_edit_offline_msi COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestEditMsi.py")
                set_tests_properties(tr_edit_offline_msi PROPERTIES TIMEOUT 180 RUN_SERIAL TRUE)
                add_test(NAME tr_edit_offscreen_page COMMAND "${Python3_EXECUTABLE}" -B
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditOffscreenPage.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --directory "${CMAKE_BINARY_DIR}/edit-offscreen-page")
                set_tests_properties(tr_edit_offscreen_page PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_capture_readiness COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditCaptureReadiness.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --directory "${CMAKE_BINARY_DIR}/edit-capture-readiness")
                set_tests_properties(tr_edit_capture_readiness PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_viewprobe_unicode COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditViewProbeUnicode.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --directory "${CMAKE_BINARY_DIR}/edit-viewprobe-unicode")
                set_tests_properties(tr_edit_viewprobe_unicode PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_viewfast_invalid COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditViewFastInvalid.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_viewfast_invalid.json")
                set_tests_properties(tr_edit_viewfast_invalid PROPERTIES TIMEOUT 100 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_document_lifetime COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditDocumentLifetime.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_document_lifetime.json")
                set_tests_properties(tr_edit_document_lifetime PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_renderer_teardown COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditRendererTeardown.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report-directory "${CMAKE_BINARY_DIR}/renderer-teardown-reports")
                set_tests_properties(tr_edit_renderer_teardown PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_page_prefetch_cancel COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditPagePrefetchCancel.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_page_prefetch_cancel.json")
                set_tests_properties(tr_edit_page_prefetch_cancel PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_annotation_visual_cache COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditAnnotationVisualCache.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_annotation_visual_cache.json")
                set_tests_properties(tr_edit_annotation_visual_cache PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_continuous_conversion COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditContinuousConversion.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_continuous_conversion.json")
                set_tests_properties(tr_edit_continuous_conversion PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_ipc COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupIpc.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_ipc.json")
                set_tests_properties(tr_edit_startup_ipc PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_primary COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupPrimary.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_primary.json")
                set_tests_properties(tr_edit_startup_primary PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_initial_fit COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditInitialFit.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_initial_fit.json")
                set_tests_properties(tr_edit_initial_fit PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_raster COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupRaster.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_raster.json")
                set_tests_properties(tr_edit_startup_raster PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_guards COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupRaster.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_guards.json" --guards-only)
                set_tests_properties(tr_edit_startup_guards PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_no_page COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupNoPage.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_no_page.json")
                set_tests_properties(tr_edit_startup_no_page PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_file_priority COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupFilePriority.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_file_priority.json")
                set_tests_properties(tr_edit_startup_file_priority PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_render_stages COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupRenderStages.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_render_stages.json")
                set_tests_properties(tr_edit_startup_render_stages PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_presentation_stages COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupPresentationStages.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_presentation_stages.json")
                set_tests_properties(tr_edit_startup_presentation_stages PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_startup_conversion_priority COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupConversionPriority.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_conversion_priority.json")
                set_tests_properties(tr_edit_startup_conversion_priority PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                if(WIN32)
                    add_test(NAME tr_edit_first_page_priority COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditFirstPagePriority.py"
                        --app "$<TARGET_FILE:TorReader>"
                        --report-directory "${CMAKE_BINARY_DIR}/first-page-priority-reports")
                    set_tests_properties(tr_edit_first_page_priority PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                endif()
                add_test(NAME tr_edit_startup_render_admission COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditStartupRenderAdmission.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report "${CMAKE_BINARY_DIR}/tr_edit_startup_render_admission.json")
                set_tests_properties(tr_edit_startup_render_admission PROPERTIES TIMEOUT 40 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                add_test(NAME tr_edit_phase_audit COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditPhaseAudit.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --report-directory "${CMAKE_BINARY_DIR}/edit-phase-reports")
                set_tests_properties(tr_edit_phase_audit PROPERTIES TIMEOUT 80 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                if(WIN32)
                    add_test(NAME tr_edit_shutdown_audit COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditShutdownAudit.py"
                        --app "$<TARGET_FILE:TorReader>"
                        --report-directory "${CMAKE_BINARY_DIR}/shutdown-audit-reports")
                    set_tests_properties(tr_edit_shutdown_audit PROPERTIES TIMEOUT 150 RUN_SERIAL TRUE
                        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
                endif()
            endif()
            add_test(NAME tr_edit_cli_workflow COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditCliWorkflow.py"
                --app "$<TARGET_FILE:TorReader>"
                --scratch-root "${CMAKE_BINARY_DIR}/edit-cli-workflow")
            set_tests_properties(tr_edit_cli_workflow PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
            if(WIN32)
                add_test(NAME tr_edit_save_app COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditSaveWorkflow.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --scratch-root "${CMAKE_BINARY_DIR}/edit-save-workflow")
                set_tests_properties(tr_edit_save_app PROPERTIES TIMEOUT 90 RUN_SERIAL TRUE
                    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
                # E6 step 4 (DE 15/12): Save As sau doi mau 2.000 net tren tep that, mo lai dung. Bo qua (77) khi thieu TR_EDIT_E6_H.
                add_test(NAME tr_edit_e6_save_reopen COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunE6SaveReopen.py"
                    --app "$<TARGET_FILE:TorReader>"
                    --scratch-root "${CMAKE_BINARY_DIR}/edit-e6-save-reopen")
                set_tests_properties(tr_edit_e6_save_reopen PROPERTIES TIMEOUT 1800 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
            endif()
            set(TR_EDIT_EXPECTED_VERSION "TorReader PDF ${PROJECT_VERSION}")
            if(TR_EDIT_BETA)
                string(APPEND TR_EDIT_EXPECTED_VERSION "-edit-beta")
            elseif(TR_BETA_NO_AI)
                string(APPEND TR_EDIT_EXPECTED_VERSION " beta1")
            endif()
            add_test(NAME tr_edit_cli_version COMMAND "${Python3_EXECUTABLE}" -B -X utf8
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditVersion.py"
                --app "$<TARGET_FILE:TorReader>" --expected "${TR_EDIT_EXPECTED_VERSION}")
            set_tests_properties(tr_edit_cli_version PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE
                ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
            set(TR_NAVPANE_APPLICATION_NAME "TorReader PDF")
            if(TR_EDIT_BETA)
                set(TR_NAVPANE_APPLICATION_NAME "TorReader Edit PDF Pro")
            endif()
            add_test(NAME tr_loi19_navigationPaneRestoresWidth COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunNavigationPaneRegression.py"
                --app "$<TARGET_FILE:TorReader>"
                --application-name "${TR_NAVPANE_APPLICATION_NAME}"
                --scratch-root "${CMAKE_BINARY_DIR}/loi19-navigation-pane")
            set_tests_properties(tr_loi19_navigationPaneRestoresWidth PROPERTIES
                TIMEOUT 300 RUN_SERIAL TRUE
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;PATH=path_list_prepend:${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
            add_test(NAME tr_edit_fix_app COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunEditFix.py"
                --app "$<TARGET_FILE:TorReader>"
                --directory "${CMAKE_BINARY_DIR}/edit-fix-app-evidence")
            set_tests_properties(tr_edit_fix_app PROPERTIES TIMEOUT 1200 SKIP_RETURN_CODE 77
                RUN_SERIAL TRUE)
            add_test(NAME tr_edit_l3_e18Video COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestL3E18Video.py")
            set_tests_properties(tr_edit_l3_e18Video PROPERTIES TIMEOUT 60 SKIP_RETURN_CODE 77)
            add_test(NAME tr_edit_l3_drawingDemoVideo COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/TestDrawingDemoVideo.py")
            set_tests_properties(tr_edit_l3_drawingDemoVideo PROPERTIES TIMEOUT 60)
            if(WIN32)
                add_executable(EditDemoH264 tests/edit/EditDemoH264.cpp)
                target_link_libraries(EditDemoH264 PRIVATE mfplat mfreadwrite mfuuid ole32)
            endif()
        endif()
        add_executable(TestEditL1HeavyUi tests/edit/TestEditL1HeavyUi.cpp)
        target_link_libraries(TestEditL1HeavyUi PRIVATE tr_edit_ui Qt6::Widgets Qt6::Test pdfium)
        add_dependencies(TestEditL1 TestEditL1Ui TestEditL1HeavyUi TestEditL0)
        if(WIN32)
            target_compile_definitions(TestEditL1 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            target_compile_definitions(TestEditL1HeavyUi PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        foreach(case hitTest marquee filters coordinates s100kSelection heavySelection)
            add_test(NAME tr_edit_l1_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL1>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l1_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_l1_${case} PROPERTIES TIMEOUT 1800
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        endforeach()
        set_tests_properties(tr_edit_l1_heavySelection PROPERTIES SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP")
        add_test(NAME tr_edit_l1_ui COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL1Ui>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l1_ui.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_l1_ui PROPERTIES TIMEOUT 30
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_test(NAME tr_edit_ui_futureIndexRelease COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL1Ui>"
            "-DTEST_CASE=releaseFutureIndex"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_ui_futureIndexRelease.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_ui_futureIndexRelease PROPERTIES TIMEOUT 30
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_test(NAME tr_edit_ui_workflowDocumentReady COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL1Ui>"
            "-DTEST_CASE=automationWaitsForDocument"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_ui_workflowDocumentReady.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_ui_workflowDocumentReady PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        add_test(NAME tr_edit_l1_heavyUi COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL1HeavyUi>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_l1_heavyUi.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_l1_heavyUi PROPERTIES TIMEOUT 120
            SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP"
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        foreach(case copy temporarySessions objects save saveOriginal saveOriginalMappedReader failedOriginalSave undoRedo opLog s100k heavy)
            add_test(NAME tr_edit_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditL0>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_${case} PROPERTIES TIMEOUT 300)
        endforeach()
        set_tests_properties(tr_edit_saveOriginalMappedReader tr_edit_failedOriginalSave
            PROPERTIES SKIP_REGULAR_EXPRESSION "SKIP")
        set_tests_properties(tr_edit_heavy PROPERTIES
            TIMEOUT 1800 SKIP_RETURN_CODE 77 SKIP_REGULAR_EXPRESSION "SKIP")
        add_test(NAME tr_edit_gate COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditGate>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_gate.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        add_test(NAME tr_edit_beta_gate COMMAND ${CMAKE_COMMAND}
            "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditBetaGate>"
            "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_beta_gate.txt"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
        set_tests_properties(tr_edit_beta_gate PROPERTIES TIMEOUT 60
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        if(WIN32)
            add_test(NAME tr_edit_offline_blocked COMMAND TestEditOffline
                "$<TARGET_FILE:TestEditL0>" "$<TARGET_FILE:TestEditGate>"
                "${CMAKE_CTEST_COMMAND}" "${CMAKE_BINARY_DIR}")
            set_tests_properties(tr_edit_offline_blocked PROPERTIES TIMEOUT 1800 SKIP_RETURN_CODE 77)
            foreach(case copy temporarySessions objects save saveOriginal saveOriginalMappedReader failedOriginalSave undoRedo opLog s100k heavy gate offline_blocked)
                set_tests_properties(tr_edit_${case} PROPERTIES
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
            endforeach()
        endif()
        add_test(NAME tr_edit_offline COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_edit_offline.py"
            --root "${CMAKE_CURRENT_SOURCE_DIR}")
        set_tests_properties(tr_edit_offline PROPERTIES TIMEOUT 30)
        if(WIN32)
            add_custom_command(TARGET TestEditL0 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:pdfium>" "$<TARGET_FILE_DIR:TestEditL0>"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:Qt6::Test>" "$<TARGET_FILE_DIR:TestEditL0>")
        endif()

        # L4: page + image ops over OpLog (independent of TorReader/main/UI).
        add_library(tr_edit_page STATIC
            src/edit/page_document.cpp
            src/edit/page_ops.cpp
            src/edit/page_image_ops.cpp)
        target_include_directories(tr_edit_page PUBLIC src)
        target_link_libraries(tr_edit_page PUBLIC tr_edit PRIVATE pdfium ${QPDF_TARGET})

        add_executable(TestEditPageL4 tests/edit/page_test_l4.cpp)
        target_include_directories(TestEditPageL4 PRIVATE src tests)
        target_link_libraries(TestEditPageL4 PRIVATE
            tr_edit_page Qt6::Test pdfium ${QPDF_TARGET})
        if(WIN32)
            target_compile_definitions(tr_edit_page PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            target_compile_definitions(TestEditPageL4 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        foreach(case
            pageReorder
            pageReorderNavigation
            pageDelete
            pageInsertBlank
            pageInsertBlankValidation
            pageInsertFromFile
            pageMerge
            pageImportLayers
            pageEditLayerPreview
            pageExternalPermissions
            pageEncryptionPreserved
            pageExternalSourceRetry
            pageSplit
            pageSplitPermissions
            pageSplitValidation
            pageSplitRangeValidation
            pageRotate
            imageAddAndReplace
            imageSharedResource
            imagePlacementValidation
            imagePixelEditValidation
            imageRotateAndCrop
            imageRotationValidation
            imageRotationTurns
            imageRotationClip
            imageCropTransparency
            e1OriginalImmutable
            e11RandomUndoRedo)
            add_test(NAME tr_edit_page_${case} COMMAND ${CMAKE_COMMAND}
                "-DTEST_EXECUTABLE=$<TARGET_FILE:TestEditPageL4>"
                "-DTEST_CASE=${case}"
                "-DTEST_LOG=${CMAKE_BINARY_DIR}/tr_edit_page_${case}.txt"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
            set_tests_properties(tr_edit_page_${case} PROPERTIES TIMEOUT 300)
            if(WIN32)
                set_tests_properties(tr_edit_page_${case} PROPERTIES
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
            endif()
        endforeach()
        if(WIN32)
            add_custom_command(TARGET TestEditPageL4 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:pdfium>" "$<TARGET_FILE_DIR:TestEditPageL4>"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:Qt6::Test>" "$<TARGET_FILE_DIR:TestEditPageL4>")
        endif()
    endif()

    add_executable(TestOfflineSettings tests/test_offline_settings.cpp src/core/Translator.cpp)
    target_include_directories(TestOfflineSettings PRIVATE src)
    target_link_libraries(TestOfflineSettings PRIVATE Qt6::Core Qt6::Network Qt6::Test)
    set_target_properties(TestOfflineSettings PROPERTIES AUTOMOC ON)
    add_test(NAME tr_goai_offline_settings COMMAND TestOfflineSettings)
    set_tests_properties(tr_goai_offline_settings PROPERTIES TIMEOUT 15)
    add_executable(TestSingleInstance tests/test_single_instance.cpp src/core/SingleInstance.cpp)
    target_include_directories(TestSingleInstance PRIVATE src)
    target_link_libraries(TestSingleInstance PRIVATE Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME tr_single_instance COMMAND TestSingleInstance)
    set_tests_properties(tr_single_instance PROPERTIES TIMEOUT 20)

    add_test(NAME tr_edit_ipc_takeover COMMAND ${CMAKE_COMMAND}
        "-DTEST_EXECUTABLE=$<TARGET_FILE:TestSingleInstance>"
        "-DTEST_CASE=takesOverAfterClosingPrimaryReleasesLock"
        "-DTEST_LOG=${CMAKE_CURRENT_BINARY_DIR}/tr_edit_ipc_takeover.txt"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
    set_tests_properties(tr_edit_ipc_takeover PROPERTIES TIMEOUT 15 RUN_SERIAL TRUE ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(TestSingleInstanceTempDir tests/test_single_instance_tempdir.cpp src/core/SingleInstance.cpp)
    target_include_directories(TestSingleInstanceTempDir PRIVATE src)
    target_link_libraries(TestSingleInstanceTempDir PRIVATE Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME tr_single_instance_tempdir COMMAND TestSingleInstanceTempDir)
    set_tests_properties(tr_single_instance_tempdir PROPERTIES TIMEOUT 25)

    add_executable(TestSingleInstanceFailures tests/test_single_instance_failures.cpp src/core/SingleInstance.cpp)
    target_include_directories(TestSingleInstanceFailures PRIVATE src)
    target_link_libraries(TestSingleInstanceFailures PRIVATE Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME tr_edit_ipc_failures COMMAND ${CMAKE_COMMAND}
        "-DTEST_EXECUTABLE=$<TARGET_FILE:TestSingleInstanceFailures>"
        "-DTEST_LOG=${CMAKE_CURRENT_BINARY_DIR}/tr_edit_ipc_failures.txt"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/RunTest.cmake")
    set_tests_properties(tr_edit_ipc_failures PROPERTIES TIMEOUT 30 RUN_SERIAL TRUE ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    add_executable(TestNoteInputKeys tests/test_note_input_keys.cpp
        src/ui/NoteInputDialog.cpp src/ui/BrandTheme.cpp)
    target_include_directories(TestNoteInputKeys PRIVATE src)
    target_link_libraries(TestNoteInputKeys PRIVATE Qt6::Widgets Qt6::Svg Qt6::Test)
    add_test(NAME tr_note_input_keys COMMAND TestNoteInputKeys)
    set_tests_properties(tr_note_input_keys PROPERTIES TIMEOUT 15)

    add_executable(TestNoteInputActivation tests/test_note_input_activation.cpp
        src/ui/NoteInputDialog.cpp src/ui/BrandTheme.cpp)
    target_include_directories(TestNoteInputActivation PRIVATE src)
    target_link_libraries(TestNoteInputActivation PRIVATE Qt6::Widgets Qt6::Svg Qt6::Test)
    add_test(NAME tr_note_input_activation COMMAND TestNoteInputActivation)
    set_tests_properties(tr_note_input_activation PROPERTIES TIMEOUT 15)
    # Existing widget regressions must also stay off the owner's desktop.
    set_tests_properties(tr_note_input_keys tr_note_input_activation PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")

    if(UNIX AND NOT APPLE AND NOT TORREADER_NO_PDFIUM)
        add_test(NAME tr_safesave COMMAND "$<TARGET_FILE:TorReader>" --safesave-test)
        add_test(NAME tr_safedelete COMMAND "$<TARGET_FILE:TorReader>" --safedelete-test)
        set_tests_properties(tr_safesave tr_safedelete PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 15
        )
    endif()

    # O8: bản đồ giữ ảnh nhỏ sidebar khi chèn trang (thuần, không GUI).
    add_executable(TestThumbKeepMap tests/edit/TestThumbKeepMap.cpp)
    target_include_directories(TestThumbKeepMap PRIVATE src)
    target_link_libraries(TestThumbKeepMap PRIVATE Qt6::Core Qt6::Test)
    add_test(NAME tr_o8_thumb_keep_map COMMAND TestThumbKeepMap)
    set_tests_properties(tr_o8_thumb_keep_map PROPERTIES TIMEOUT 60)
    # CEO 06h55 b1: --render-worker cua chinh TorReader (QSharedMemory + PDFium rieng).
    if(NOT TORREADER_NO_PDFIUM)
        add_executable(TestRenderWorker tests/edit/TestRenderWorker.cpp)
        target_link_libraries(TestRenderWorker PRIVATE Qt6::Core Qt6::Test)
        add_dependencies(TestRenderWorker TorReader)
        add_test(NAME tr_render_worker COMMAND TestRenderWorker)
        set_tests_properties(tr_render_worker PROPERTIES TIMEOUT 120
            ENVIRONMENT "TR_RENDER_WORKER_EXE=$<TARGET_FILE:TorReader>")
    endif()
    # O8: chèn trang qua ThumbnailPanel + ThumbnailRenderPool thật (không GUI cửa sổ chính).
    if(NOT TORREADER_NO_PDFIUM)
        add_executable(TestO8ThumbInsert
            tests/edit/TestO8ThumbInsert.cpp
            src/ui/ThumbnailPanel.cpp src/ui/SearchPanel.cpp src/ui/OcrPanel.cpp
            src/ui/ToolsSidebar.cpp src/ui/ToolsPanel.cpp src/core/PdfSigner.cpp
            src/ui/BrandTheme.cpp src/ui/PageThumbListWidget.cpp src/ui/SignaturePanel.cpp
            src/ui/NoteInputDialog.cpp src/ui/ToolCatalog.cpp
            src/core/OcrEngine.cpp src/core/PageOrderPdf.cpp src/core/PdfViewRotate.cpp src/core/VirtualPrinter.cpp
            src/annotations/AnnotationManager.cpp
            src/core/PdfDocument.cpp src/core/PdfRenderer.cpp src/core/PdfEditor.cpp
            src/core/ThumbnailRenderPool.cpp src/core/PageCache.cpp src/core/TileCacheFile.cpp
            src/core/PdfLinks.cpp src/core/VectorLayer.cpp src/core/VectorCacheFile.cpp
            src/core/VectorGpuRenderer.cpp src/core/ForeignAnnotLayer.cpp
            src/core/GeomSimplify.cpp src/core/EarlyOpen.cpp src/core/EarlyPreview.cpp
            src/core/OcrTextLayer.cpp src/annotations/AnnotationManager.cpp
            src/core/AtomicFileReplace.cpp
            resources/resources.qrc)
        target_include_directories(TestO8ThumbInsert PRIVATE src tests)
        target_link_libraries(TestO8ThumbInsert PRIVATE tr_edit_ui Qt6::Test Qt6::Widgets
            Qt6::OpenGLWidgets Qt6::Svg Qt6::Concurrent pdfium ${QPDF_TARGET} OpenSSL::Crypto)
        if(WIN32)
            # PageCache.cpp dung dbghelp (trCallerStackNames) — link thieu lam TestO8ThumbInsert khong link tren Windows.
            target_link_libraries(TestO8ThumbInsert PRIVATE dbghelp)
            target_compile_definitions(TestO8ThumbInsert PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_test(NAME tr_o8_thumb_insert COMMAND TestO8ThumbInsert)
        # T1b (DE 19/12): snapshot chu thich giu QuadPoints. Cung bo nguon voi TestO8ThumbInsert (AnnotationManager).
        add_executable(TestAnnotSnapshotQuads
            tests/edit/TestAnnotSnapshotQuads.cpp
            src/ui/ThumbnailPanel.cpp src/ui/SearchPanel.cpp src/ui/OcrPanel.cpp
            src/ui/ToolsSidebar.cpp src/ui/ToolsPanel.cpp src/core/PdfSigner.cpp
            src/ui/BrandTheme.cpp src/ui/PageThumbListWidget.cpp src/ui/SignaturePanel.cpp
            src/ui/NoteInputDialog.cpp src/ui/ToolCatalog.cpp
            src/core/OcrEngine.cpp src/core/PageOrderPdf.cpp src/core/PdfViewRotate.cpp src/core/VirtualPrinter.cpp
            src/annotations/AnnotationManager.cpp
            src/core/PdfDocument.cpp src/core/PdfRenderer.cpp src/core/PdfEditor.cpp
            src/core/ThumbnailRenderPool.cpp src/core/PageCache.cpp src/core/TileCacheFile.cpp
            src/core/PdfLinks.cpp src/core/VectorLayer.cpp src/core/VectorCacheFile.cpp
            src/core/VectorGpuRenderer.cpp src/core/ForeignAnnotLayer.cpp
            src/core/GeomSimplify.cpp src/core/EarlyOpen.cpp src/core/EarlyPreview.cpp
            src/core/OcrTextLayer.cpp
            src/core/AtomicFileReplace.cpp
            resources/resources.qrc)
        target_include_directories(TestAnnotSnapshotQuads PRIVATE src tests)
        target_link_libraries(TestAnnotSnapshotQuads PRIVATE tr_edit_ui Qt6::Test Qt6::Widgets
            Qt6::OpenGLWidgets Qt6::Svg Qt6::Concurrent pdfium ${QPDF_TARGET} OpenSSL::Crypto)
        if(WIN32)
            target_compile_definitions(TestAnnotSnapshotQuads PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
            target_link_libraries(TestAnnotSnapshotQuads PRIVATE dbghelp)
        endif()
        add_test(NAME tr_annot_snapshot_quads COMMAND TestAnnotSnapshotQuads)
        set_tests_properties(tr_o8_thumb_insert PROPERTIES TIMEOUT 180
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins")
        # CEO 14/12 18h15 muc 3: comment chua luu xoa (Delete) + Ctrl+Z qua phim that, Continuous va Single.
        if(TARGET TorReader)
            add_test(NAME tr_note_delete_undo_exe
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/note_delete_selftest_exe.py
                        $<TARGET_FILE:TorReader> ${CMAKE_BINARY_DIR}/note_delete_selftest)
            set_tests_properties(tr_note_delete_undo_exe PROPERTIES TIMEOUT 600)
        endif()
        # O8 exe thật: TorReader.exe --tr-selftest-o8 (chèn 2 trang vào tệp 200 trang, ngưỡng CEO 14/12).
        if(TARGET TorReader)
            add_test(NAME tr_o8_selftest_exe
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/o8_selftest_exe.py
                        $<TARGET_FILE:TorReader> ${CMAKE_BINARY_DIR}/o8_selftest)
            set_tests_properties(tr_o8_selftest_exe PROPERTIES TIMEOUT 900)
            # O8 đỏ-thật: cùng exe, tắt giữ ảnh nhỏ ⇒ phải ĐỎ (WILL_FAIL = ctest xanh khi kiểm tra đỏ).
            add_test(NAME tr_o8_selftest_exe_red_control
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/o8_selftest_exe.py
                        $<TARGET_FILE:TorReader> ${CMAKE_BINARY_DIR}/o8_selftest_red)
            set_tests_properties(tr_o8_selftest_exe_red_control PROPERTIES TIMEOUT 900 WILL_FAIL TRUE
                ENVIRONMENT "TR_O8_DISABLE_KEEPMAP=1")
        endif()
        # E3 exe thật (DE 14/12): hit-test trang 108 H (673.797 đối tượng) max ≤ 15 ms.
        set(TR_EDIT_E3_PDF "D:/_e2/H.pdf" CACHE FILEPATH "PDF H (chỉ đọc) cho tr_e3_hit_exe")
        if(TARGET TorReader AND EXISTS "${TR_EDIT_E3_PDF}")
            add_test(NAME tr_e3_hit_exe
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/E3_measure_exe.py
                        $<TARGET_FILE:TorReader> ${TR_EDIT_E3_PDF} ${CMAKE_BINARY_DIR}/e3_hit_exe.json)
            set_tests_properties(tr_e3_hit_exe PROPERTIES TIMEOUT 1200)
        endif()
        # E6 exe thật (DE 14/12 14h06): đổi thuộc tính 2.000 nét ≤ 50 ms. ĐỎ hiện tại (đo ~5,6 s).
        set(TR_EDIT_E6_PDF "D:/_e2/H.pdf" CACHE FILEPATH "PDF H (chỉ đọc) cho tr_e6_props_exe")
        if(TARGET TorReader AND EXISTS "${TR_EDIT_E6_PDF}")
            add_test(NAME tr_e6_props_exe
                COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/edit/E6_measure_exe.py
                        $<TARGET_FILE:TorReader> ${TR_EDIT_E6_PDF} ${CMAKE_BINARY_DIR}/e6_props.json)
            set_tests_properties(tr_e6_props_exe PROPERTIES TIMEOUT 1600)
        endif()
    endif()

    if(NOT TORREADER_NO_PDFIUM)
        add_executable(TestPageReorder
            tests/test_page_reorder.cpp
            src/ui/PageThumbListWidget.cpp
            src/ui/PageThumbListWidget.h
            src/core/PageOrderPdf.cpp
            src/core/PageOrderPdf.h
            src/ui/PageOrderUtil.h
        )
        target_include_directories(TestPageReorder PRIVATE
            src src/ui src/core
            ${CMAKE_CURRENT_BINARY_DIR}
            ${PDFIUM_DIR}/include
        )
        target_link_libraries(TestPageReorder PRIVATE
            Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Test pdfium
        )
        set_target_properties(TestPageReorder PROPERTIES
            AUTOMOC ON
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        )
        add_test(NAME tr_th1_page_reorder COMMAND TestPageReorder)
        set_tests_properties(tr_th1_page_reorder PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_LOGGING_RULES=qt.qpa.*=false;QT_OPENGL=software"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
            TIMEOUT 180
        )
        # pdfium.dll + Qt6Test.dll must sit next to the test executable
        # (windeployqt only deploys the libraries TorReader itself links).
        if(WIN32)
            add_custom_command(TARGET TestPageReorder POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${PDFIUM_DIR}/bin/pdfium.dll"
                    "$<TARGET_FILE_DIR:TestPageReorder>/pdfium.dll"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:Qt6::Test>"
                    "$<TARGET_FILE_DIR:TestPageReorder>/"
            )
        endif()
    endif()

    if(NOT TORREADER_NO_PDFIUM)
        add_executable(TestCompareBk01
            tests/test_compare_bk01.cpp
            src/core/PdfCompare.cpp
            src/core/PdfCompare.h
            src/ui/CompareDialog.cpp
            src/ui/CompareDialog.h
            src/ui/BrandTheme.cpp
            src/ui/BrandTheme.h
        )
        target_include_directories(TestCompareBk01 PRIVATE
            src src/ui src/core
            ${CMAKE_CURRENT_BINARY_DIR}
            ${PDFIUM_DIR}/include
        )
        target_link_libraries(TestCompareBk01 PRIVATE
            Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg Qt6::Concurrent Qt6::Test pdfium
        )
        set_target_properties(TestCompareBk01 PROPERTIES
            AUTOMOC ON
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        )
        if(WIN32)
            target_compile_definitions(TestCompareBk01 PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        endif()
        add_test(NAME tr_compare_bk01 COMMAND TestCompareBk01)
        set_tests_properties(tr_compare_bk01 PROPERTIES
            TIMEOUT 120
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_LOGGING_RULES=qt.qpa.*=false"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>;QT_PLUGIN_PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>/../plugins"
        )
        if(WIN32)
            add_custom_command(TARGET TestCompareBk01 POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${PDFIUM_DIR}/bin/pdfium.dll"
                    "$<TARGET_FILE_DIR:TestCompareBk01>/pdfium.dll"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:Qt6::Test>"
                    "$<TARGET_FILE_DIR:TestCompareBk01>/"
            )
        endif()
    endif()

    # Legacy merge test: only build it when its source actually exists.
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_merge.cpp")
        add_executable(TestMerge tests/test_merge.cpp src/core/PdfEditor.cpp)
        target_include_directories(TestMerge PRIVATE src)
        target_link_libraries(TestMerge PRIVATE Qt6::Core ${QPDF_TARGET})
        set_target_properties(TestMerge PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    endif()

    if(UNIX AND NOT APPLE AND NOT TORREADER_NO_PDFIUM)
        find_package(Python3 COMPONENTS Interpreter QUIET)
        find_program(XVFB_RUN_EXECUTABLE xvfb-run)
        if(Python3_Interpreter_FOUND AND XVFB_RUN_EXECUTABLE)
            add_test(NAME tr_acceptance_commands
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_acceptance_commands.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_acceptance_commands PROPERTIES TIMEOUT 40)
            add_test(NAME tr_about_contrast
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_about_contrast.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_about_contrast PROPERTIES TIMEOUT 20)
            add_test(NAME tr_acceptance_actions
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_acceptance_actions.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_acceptance_actions PROPERTIES TIMEOUT 70)
            add_test(NAME tr_scroll_page_pixels
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_scroll_page_pixels.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_scroll_page_pixels PROPERTIES TIMEOUT 100)
            add_test(NAME tr_comment_tools_modes
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_comment_tools_modes.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_comment_tools_modes PROPERTIES TIMEOUT 160)
            add_test(NAME tr_fast_zoom_antialias
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fast_zoom_antialias.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_fast_zoom_antialias PROPERTIES TIMEOUT 55)
            add_test(NAME tr_vector_first_paint
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vector_first_paint.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_vector_first_paint PROPERTIES TIMEOUT 75)
            add_test(NAME tr_continuous_vector_paint
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_continuous_vector_paint.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_continuous_vector_paint PROPERTIES TIMEOUT 85)
            add_test(NAME tr_quality_vector_text_pixels
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_quality_vector_text_pixels.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_quality_vector_text_pixels PROPERTIES TIMEOUT 75)
            add_test(NAME tr_vector_viewport_paint
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_vector_viewport_paint.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_vector_viewport_paint PROPERTIES TIMEOUT 130)
            add_test(NAME tr_markup_lock
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_markup_lock.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_markup_lock PROPERTIES TIMEOUT 45)
            add_test(NAME tr_text_markup_queue
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_text_markup_queue.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_text_markup_queue PROPERTIES TIMEOUT 180)
            add_test(NAME tr_markup_priority
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_markup_priority.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_markup_priority PROPERTIES TIMEOUT 90)
            add_test(NAME tr_pending_cache_trim
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_pending_cache_trim.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_pending_cache_trim PROPERTIES TIMEOUT 30)
            add_test(NAME tr_markup_pending
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_markup_pending.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_markup_pending PROPERTIES TIMEOUT 100)
            add_test(NAME tr_early_markup_cache
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_early_markup_cache.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_early_markup_cache PROPERTIES TIMEOUT 120)
            add_test(NAME tr_heavy_visual_retry
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_heavy_visual_retry.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_heavy_visual_retry PROPERTIES TIMEOUT 70)
            add_test(NAME tr_single_instance_gui
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_single_instance_gui.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_single_instance_gui PROPERTIES TIMEOUT 70)
            add_test(NAME tr_desktop_memory
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_desktop_memory.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_desktop_memory PROPERTIES TIMEOUT 180)
            add_test(NAME tr_page_cache_memory
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_page_cache_memory.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_page_cache_memory PROPERTIES TIMEOUT 45)
            add_test(NAME tr_thumbnail_memory
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_thumbnail_memory.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_thumbnail_memory PROPERTIES TIMEOUT 30)
            add_test(NAME tr_thumbnail_render_safety
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_thumbnail_render_safety.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_thumbnail_render_safety PROPERTIES TIMEOUT 30)
            add_test(NAME tr_initial_annot_overlay
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_initial_annot_overlay.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_initial_annot_overlay PROPERTIES TIMEOUT 90)
            add_test(NAME tr_fast_markup_pixels
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_fast_markup_pixels.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_fast_markup_pixels PROPERTIES TIMEOUT 150)
            add_test(NAME tr_p1_render_lifecycle
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_render_lifecycle.py"
                    "$<TARGET_FILE:TorReader>"
                    "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_p1_render_lifecycle PROPERTIES TIMEOUT 240)
            add_test(NAME tr_p1_quality_tab_recovery
                COMMAND "${Python3_EXECUTABLE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_quality_tab_recovery.py"
                    "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}")
            set_tests_properties(tr_p1_quality_tab_recovery PROPERTIES TIMEOUT 45)
            foreach(scenario reentry region raster-state)
                add_test(NAME tr_p1_recovery_${scenario}
                    COMMAND "${Python3_EXECUTABLE}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_p1_render_recovery.py"
                        "$<TARGET_FILE:TorReader>" "${CMAKE_CURRENT_BINARY_DIR}" "${scenario}")
                set_tests_properties(tr_p1_recovery_${scenario} PROPERTIES TIMEOUT 40)
            endforeach()
        endif()
    endif()
endif()

# ── Packaging (Windows portable) ──────────────────────────────────────────────
if(WIN32)
    # Copy PDFium DLL
    add_custom_command(TARGET TorReader POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PDFIUM_DIR}/bin/pdfium.dll"
            $<TARGET_FILE_DIR:TorReader>
        COMMENT "Copying pdfium.dll"
    )
    # windeployqt để bundle Qt DLLs
    find_program(WINDEPLOYQT windeployqt HINTS "${Qt6_DIR}/../../../bin")
    if(WINDEPLOYQT)
        add_custom_command(TARGET TorReader POST_BUILD
            COMMAND ${WINDEPLOYQT}
                --no-translations
                --no-system-d3d-compiler
                $<TARGET_FILE:TorReader>
            COMMAND ${CMAKE_COMMAND} -E rm -f
                "$<TARGET_FILE_DIR:TorReader>/dxcompiler.dll"
                "$<TARGET_FILE_DIR:TorReader>/dxil.dll"
            COMMENT "Running windeployqt"
        )
    endif()

    # Copy QPDF DLL (vcpkg x64-windows: DLL lives next to the .lib import lib)
    if(QPDF_LIB)
        get_filename_component(_qpdf_lib_dir "${QPDF_LIB}" DIRECTORY)
        # vcpkg layout: lib/ → ../bin/
        file(GLOB _qpdf_dlls
            "${_qpdf_lib_dir}/../bin/qpdf*.dll"
            "${_qpdf_lib_dir}/qpdf*.dll"
        )
        foreach(_dll ${_qpdf_dlls})
            add_custom_command(TARGET TorReader POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${_dll}" $<TARGET_FILE_DIR:TorReader>
                COMMENT "Copying ${_dll}"
            )
        endforeach()
    elseif(qpdf_FOUND)
        # Installed via find_package(qpdf CONFIG) — target carries DLL path
        add_custom_command(TARGET TorReader POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:qpdf::libqpdf>
                $<TARGET_FILE_DIR:TorReader>
            COMMENT "Copying qpdf DLL (from imported target)"
        )
    endif()
endif()

# ── Copy third-party license files to output (PDF builds only) ──────────────
if(TR_EDIT_BETA)
    add_custom_command(TARGET TorReader POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_SOURCE_DIR}/resources/legal/EULA.txt"
            "${CMAKE_SOURCE_DIR}/resources/legal/EULA.vi.txt"
            $<TARGET_FILE_DIR:TorReader>
        COMMENT "Copying Edit beta EULA (English and Vietnamese)" VERBATIM)
endif()

# POST_BUILD + $<TARGET_FILE_DIR:TorReader> de dich giai dung theo TUNG cau
# hinh. MSVC da cau hinh: exe that o <out>/Release/, file(COPY) luc cau hinh
# chi vao <out>/ => tessdata/licenses nam sai cho, OCR khong thay goi nguon.
# Tren Linux (Ninja mot cau hinh) hai cho trung nhau nen loi cu bi bo sot.
if(NOT TORREADER_NO_PDFIUM)
    set(_license_dir "${CMAKE_SOURCE_DIR}/dist")
    if(NOT EXISTS "${_license_dir}/THIRD-PARTY-LICENSES.txt")
        set(_license_dir "${CMAKE_SOURCE_DIR}/dist-release/TorReaderPDF-2.5.0")
    endif()
    add_custom_command(TARGET TorReader POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${_license_dir}/THIRD-PARTY-LICENSES.txt"
            $<TARGET_FILE_DIR:TorReader>
        COMMENT "Copying THIRD-PARTY-LICENSES.txt" VERBATIM)
    add_custom_command(TARGET TorReader POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${_license_dir}/licenses"
            "$<TARGET_FILE_DIR:TorReader>/licenses"
        COMMENT "Copying dist/licenses" VERBATIM)
    # Tesseract traineddata: chép eng + vie vào thư mục cạnh file chạy
    # (spec OCR 3a muc 4). OcrEngine::tessdataDir() tim tai appDir/tessdata.
    if(EXISTS "${CMAKE_SOURCE_DIR}/resources/tessdata")
        add_custom_command(TARGET TorReader POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_SOURCE_DIR}/resources/tessdata"
                "$<TARGET_FILE_DIR:TorReader>/tessdata"
            COMMENT "Copying resources/tessdata" VERBATIM)
    endif()
endif()
