cmake_minimum_required(VERSION 3.28)

file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" FLUX_VERSION LIMIT_COUNT 1)
string(STRIP "${FLUX_VERSION}" FLUX_VERSION)
if(NOT FLUX_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "VERSION must contain a semantic version such as 0.1.1")
endif()

project(Flux
    VERSION ${FLUX_VERSION}
    DESCRIPTION "One interface. Every package manager."
    LANGUAGES CXX
)

include(GNUInstallDirs)

# Release is the default build type (matches the Justfile).
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set_property(CACHE CMAKE_BUILD_TYPE PROPERTY STRINGS
    Debug Release RelWithDebInfo MinSizeRel)

option(FLUX_NATIVE   "Tune the build for the host CPU (-march=native)" ON)
option(FLUX_WERROR   "Treat compiler warnings as errors" OFF)
option(FLUX_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(WARNING
        "Flux is tuned for Clang, but ${CMAKE_CXX_COMPILER_ID} is being used. "
        "Clang-specific flags (thin LTO) will be skipped.")
endif()

# CONFIGURE_DEPENDS makes the build re-glob when files are added or removed.
file(GLOB_RECURSE FLUX_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)

if(NOT FLUX_SOURCES)
    message(FATAL_ERROR
        "No C++ sources found in ${CMAKE_CURRENT_SOURCE_DIR}/src. "
        "Add at least one .cpp file (for example src/main.cpp).")
endif()

add_executable(flux ${FLUX_SOURCES})
add_executable(Flux::flux ALIAS flux)

target_include_directories(flux PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/app"
)

find_package(Vulkan REQUIRED)
find_package(glfw3 3.3 REQUIRED)
find_package(Freetype REQUIRED)
find_package(Fontconfig REQUIRED)
find_package(PNG REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(RSVG REQUIRED IMPORTED_TARGET librsvg-2.0)
find_program(GLSLANG_VALIDATOR glslangValidator REQUIRED)

set(FLUX_GENERATED_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(FLUX_SHADER_HEADERS)
foreach(FLUX_SHADER
    text.vert text.frag
    image.vert image.frag
    rect.vert rect.frag
    blur.vert blur.frag)
  string(REPLACE "." "_" FLUX_SHADER_NAME "${FLUX_SHADER}")
  set(FLUX_SHADER_SOURCE
      "${CMAKE_CURRENT_SOURCE_DIR}/src/app/render/shaders/${FLUX_SHADER}")
  set(FLUX_SHADER_HEADER
      "${FLUX_GENERATED_DIR}/flux_shader_${FLUX_SHADER_NAME}.hpp")
  add_custom_command(
    OUTPUT "${FLUX_SHADER_HEADER}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${FLUX_GENERATED_DIR}"
    COMMAND "${GLSLANG_VALIDATOR}" -V --target-env vulkan1.3
            --vn "flux_shader_${FLUX_SHADER_NAME}"
            "${FLUX_SHADER_SOURCE}" -o "${FLUX_SHADER_HEADER}"
    DEPENDS "${FLUX_SHADER_SOURCE}"
    COMMENT "Compiling Vulkan shader ${FLUX_SHADER}"
    VERBATIM)
  list(APPEND FLUX_SHADER_HEADERS "${FLUX_SHADER_HEADER}")
endforeach()

target_sources(flux PRIVATE ${FLUX_SHADER_HEADERS})
target_include_directories(flux PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/app"
    "${FLUX_GENERATED_DIR}"
)
target_link_libraries(flux PRIVATE
    Vulkan::Vulkan
    glfw
    Freetype::Freetype
    Fontconfig::Fontconfig
    PNG::PNG
    PkgConfig::RSVG
)
set_source_files_properties(${FLUX_SHADER_HEADERS} PROPERTIES
    GENERATED TRUE
)
add_custom_target(flux_shaders DEPENDS ${FLUX_SHADER_HEADERS})
add_dependencies(flux flux_shaders)
target_compile_definitions(flux PRIVATE
    FLUX_ASSET_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/src/assets\"
    FLUX_INSTALL_ASSET_DIR=\"${CMAKE_INSTALL_FULL_DATADIR}/flux/assets\"
    FLUX_VERSION=\"${PROJECT_VERSION}\"
)

set_target_properties(flux PROPERTIES
    CXX_STANDARD 26
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

target_compile_options(flux PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wformat=2
    -Wundef
    -Wcast-align
    -Wnon-virtual-dtor
    -Woverloaded-virtual
    -Wdouble-promotion
    -pipe
    $<$<BOOL:${FLUX_WERROR}>:-Werror>
    $<$<CONFIG:Release>:-O3>
)

if(FLUX_NATIVE)
    target_compile_options(flux PRIVATE -march=native)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_compile_options(flux PRIVATE $<$<CONFIG:Release>:-flto=thin>)
    target_link_options(flux PRIVATE $<$<CONFIG:Release>:-flto=thin>)
elseif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # -flto=auto lets GCC split LTRANS jobs across all available cores (or the
    # make jobserver) instead of compiling them serially.
    target_compile_options(flux PRIVATE $<$<CONFIG:Release>:-flto=auto>)
    target_link_options(flux PRIVATE $<$<CONFIG:Release>:-flto=auto>)
endif()

if(FLUX_SANITIZE)
    target_compile_options(flux PRIVATE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer)
    target_link_options(flux PRIVATE -fsanitize=address,undefined)
endif()

install(TARGETS flux RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY src/assets/ DESTINATION ${CMAKE_INSTALL_DATADIR}/flux/assets)
install(FILES src/assets/flux.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES src/assets/icons/Flux.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps
    RENAME flux.svg)

set(CPACK_PACKAGE_NAME "flux")
set(CPACK_PACKAGE_VENDOR "Flux contributors")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "A lightweight Linux software center")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_FILE_NAME "flux-${PROJECT_VERSION}-${CMAKE_SYSTEM_PROCESSOR}")
set(CPACK_PACKAGE_CONTACT "Flux contributors")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Flux contributors")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/dimunyx/Flux")
# Match the RPM release and let CPack name the file
# flux_<version>-<release>_<architecture>.deb.
set(CPACK_DEBIAN_PACKAGE_RELEASE "1")
set(CPACK_DEBIAN_FILE_NAME "DEB-DEFAULT")
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-only")
set(CPACK_RPM_PACKAGE_URL "https://github.com/dimunyx/Flux")
set(CPACK_RPM_PACKAGE_RELEASE "1")
set(CPACK_RPM_FILE_NAME "RPM-DEFAULT")
include(CPack)

include(CTest)
