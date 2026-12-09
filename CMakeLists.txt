cmake_minimum_required(VERSION 3.13)
project(aprs_decoder)

# Plain C++17, no dependencies beyond SDR++ itself. Builds out-of-tree (Linux) or in-tree
# as decoder_modules/aprs_decoder (Windows, see windows/build.ps1).
#
# Map tiles are fetched over HTTPS with WinHTTP on Windows and with the system libcurl, loaded at run time,
# on Linux and macOS, so neither is needed to build. PNG decoding uses the stb_image copy bundled with SDR++.

file(GLOB SRC "${CMAKE_CURRENT_SOURCE_DIR}/module/*.cpp" "${CMAKE_CURRENT_SOURCE_DIR}/core/*.cpp")

if (NOT SDRPP_MODULE_CMAKE)
    set(SDRPP_MODULE_CMAKE "/usr/share/cmake/Modules/sdrpp_module.cmake")
endif ()
include(${SDRPP_MODULE_CMAKE})

target_include_directories(aprs_decoder PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/core/")

if (MSVC)
    # _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR: VS 2022 17.10+ builds crash on std::mutex when an older msvcp140.dll is loaded
    target_compile_definitions(aprs_decoder PRIVATE NOMINMAX _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS _DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR)
    target_compile_options(aprs_decoder PRIVATE /utf-8)
    target_link_libraries(aprs_decoder PRIVATE winhttp)
else ()
    target_link_libraries(aprs_decoder PRIVATE ${CMAKE_DL_LIBS})
    # Bind our own symbols internally so other modules cannot interpose them
    if (NOT APPLE)
        target_link_options(aprs_decoder PRIVATE -Wl,-Bsymbolic)
    endif ()
endif ()
