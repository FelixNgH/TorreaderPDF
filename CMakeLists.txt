cmake_minimum_required(VERSION 3.25)
project(TorReader VERSION 2.5.0 LANGUAGES CXX)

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

# ── Tests (optional, -DBUILD_TESTS=ON) ────────────────────────────────────────
# TR-TH1: the page drag/drop regression test MUST run headless. The platform is
# pinned to "offscreen" both here (CTest ENVIRONMENT) and in the test's main(),
# so no window can ever appear on the owner's desktop.
if(BUILD_TESTS)
    enable_testing()
    find_package(Qt6 REQUIRED COMPONENTS Test)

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

    add_executable(TestSingleInstanceTempDir tests/test_single_instance_tempdir.cpp src/core/SingleInstance.cpp)
    target_include_directories(TestSingleInstanceTempDir PRIVATE src)
    target_link_libraries(TestSingleInstanceTempDir PRIVATE Qt6::Core Qt6::Network Qt6::Test)
    add_test(NAME tr_single_instance_tempdir COMMAND TestSingleInstanceTempDir)
    set_tests_properties(tr_single_instance_tempdir PROPERTIES TIMEOUT 25)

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

    if(UNIX AND NOT APPLE AND NOT TORREADER_NO_PDFIUM)
        add_test(NAME tr_safesave COMMAND "$<TARGET_FILE:TorReader>" --safesave-test)
        add_test(NAME tr_safedelete COMMAND "$<TARGET_FILE:TorReader>" --safedelete-test)
        set_tests_properties(tr_safesave tr_safedelete PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 15
        )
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
# POST_BUILD + $<TARGET_FILE_DIR:TorReader> de dich giai dung theo TUNG cau
# hinh. MSVC da cau hinh: exe that o <out>/Release/, file(COPY) luc cau hinh
# chi vao <out>/ => tessdata/licenses nam sai cho, OCR khong thay goi nguon.
# Tren Linux (Ninja mot cau hinh) hai cho trung nhau nen loi cu bi bo sot.
if(NOT TORREADER_NO_PDFIUM)
    set(_license_dir "${CMAKE_SOURCE_DIR}/dist")
    if(NOT EXISTS "${_license_dir}/THIRD-PARTY-LICENSES.txt")
        set(_license_dir "${CMAKE_SOURCE_DIR}/dist-release/TorReaderPDF-${PROJECT_VERSION}")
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
