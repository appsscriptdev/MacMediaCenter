cmake_minimum_required(VERSION 3.24)
project(MacMediaCenter VERSION 1.0.0 LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_OBJCXX_STANDARD 17)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

# Detect Homebrew prefix (arm64 vs x86_64)
if(EXISTS "/opt/homebrew")
    set(BREW_PREFIX "/opt/homebrew")
elseif(EXISTS "/usr/local/Homebrew")
    set(BREW_PREFIX "/usr/local")
else()
    set(BREW_PREFIX "/opt/homebrew")
endif()

list(APPEND CMAKE_PREFIX_PATH
    "${BREW_PREFIX}"
    "${BREW_PREFIX}/opt/openssl"
    "${BREW_PREFIX}/opt/curl"
    "${BREW_PREFIX}/opt/sqlite"
    "${BREW_PREFIX}/opt/sdl2"
)
set(OPENSSL_ROOT_DIR "${BREW_PREFIX}/opt/openssl")
set(ENV{PKG_CONFIG_PATH}
    "${BREW_PREFIX}/lib/pkgconfig:${BREW_PREFIX}/opt/libarchive/lib/pkgconfig:${BREW_PREFIX}/opt/sqlite/lib/pkgconfig:${BREW_PREFIX}/opt/curl/lib/pkgconfig:${BREW_PREFIX}/opt/openssl/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}"
)

find_package(SDL2 REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(MPV REQUIRED IMPORTED_TARGET mpv)
pkg_check_modules(LIBTORRENT REQUIRED IMPORTED_TARGET libtorrent-rasterbar)
find_package(CURL REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(nlohmann_json REQUIRED)

# Fetch Dear ImGui (docking branch)
include(FetchContent)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG docking
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

set(IMGUI_SOURCES
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl2.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_metal.mm
)

set_source_files_properties(
    ${imgui_SOURCE_DIR}/backends/imgui_impl_metal.mm
    PROPERTIES COMPILE_FLAGS "-fobjc-arc"
)

add_library(imgui_metal_sdl2 STATIC ${IMGUI_SOURCES})
target_include_directories(imgui_metal_sdl2 PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${SDL2_INCLUDE_DIRS}
)
target_link_libraries(imgui_metal_sdl2 PUBLIC
    SDL2::SDL2
    "-framework Metal"
    "-framework MetalKit"
    "-framework QuartzCore"
    "-framework Cocoa"
    "-framework Foundation"
)

# Application sources
set(MMC_OBJCXX_SOURCES
    src/platform/KeychainBridge.mm
    src/platform/GooglePickerBridge.mm
    src/platform/MetalRenderer.mm
)

set_source_files_properties(
    ${MMC_OBJCXX_SOURCES}
    PROPERTIES COMPILE_FLAGS "-fobjc-arc"
)

set(MMC_CORE_SOURCES
    src/auth/OAuthPKCE.cpp
    src/drive/DriveClient.cpp
    src/library/LibraryDatabase.cpp
    src/library/TmdbMetadata.cpp
)

set(MMC_APP_SOURCES
    src/main.cpp
    ${MMC_OBJCXX_SOURCES}
    ${MMC_CORE_SOURCES}
    src/input/GamepadManager.cpp
    src/player/MpvEngine.cpp
    src/torrent/TorrentManager.cpp
    src/ui/LibraryView.cpp
    src/ui/PlayerOverlay.cpp
    src/ui/SetupWizard.cpp
)

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
    "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
    @ONLY
)

set(MMC_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/AppIcon.icns")
set_source_files_properties(
    "${MMC_APP_ICON}"
    PROPERTIES MACOSX_PACKAGE_LOCATION "Resources"
)

add_executable(MacMediaCenter MACOSX_BUNDLE ${MMC_APP_SOURCES} "${MMC_APP_ICON}")
set_target_properties(MacMediaCenter PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
)

target_include_directories(MacMediaCenter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_options(MacMediaCenter PRIVATE -Wall -Wextra)

target_link_libraries(MacMediaCenter PRIVATE
    imgui_metal_sdl2
    SDL2::SDL2
    PkgConfig::MPV
    PkgConfig::LIBTORRENT
    CURL::libcurl
    SQLite3::SQLite3
    OpenSSL::Crypto
    nlohmann_json::nlohmann_json
    "-framework Cocoa"
    "-framework WebKit"
    "-framework Security"
    "-framework Metal"
    "-framework MetalKit"
    "-framework QuartzCore"
    "-framework CoreFoundation"
    "-framework UniformTypeIdentifiers"
)

# Unit tests target for core logic (PKCE, regex parser, SQLite CRUD)
add_executable(macmediacenter_tests
    tests/core_tests.cpp
    src/platform/KeychainBridge.mm
    src/auth/OAuthPKCE.cpp
    src/drive/DriveClient.cpp
    src/library/LibraryDatabase.cpp
    src/library/TmdbMetadata.cpp
)
target_include_directories(macmediacenter_tests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_compile_options(macmediacenter_tests PRIVATE -Wall -Wextra)
target_link_libraries(macmediacenter_tests PRIVATE
    CURL::libcurl
    SQLite3::SQLite3
    OpenSSL::Crypto
    nlohmann_json::nlohmann_json
    "-framework Security"
    "-framework Foundation"
    "-framework Cocoa"
    "-framework UniformTypeIdentifiers"
)
