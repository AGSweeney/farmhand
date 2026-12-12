# crun.exe, the Windows farm host runner (and fakessh.exe, a test helper; not distributed).
#   MinGW:  cmake -S host/win -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build-win
#   MSVC:   cmake -S host/win -B build-win -G "Visual Studio 17 2022" && cmake --build build-win --config Release
# -s strips symbols only (the version resource and manifest stay). The result is one static exe
# without DLL dependencies beyond Windows itself.
cmake_minimum_required(VERSION 3.15)
project(crun VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")   # static CRT
option(CRUN_TEST_TOOLS "Build fakessh.exe for test/selftest-win.ps1" ON)

# crun.rc: version information (product farmhand) and the manifest (asInvoker, Windows 10/11, long paths)
add_executable(crun crun.cpp crun.rc)
configure_file(crun_version.h.in crun_version.h)
target_include_directories(crun PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(crun PRIVATE CRUN_VERSION="${PROJECT_VERSION}" UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(crun PRIVATE pdh ole32 oleaut32 wbemuuid shell32 advapi32)
if(MINGW)
    target_link_options(crun PRIVATE -static $<$<CONFIG:Release>:-s>)
elseif(MSVC)
    target_compile_options(crun PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W3 /utf-8>)
    target_link_options(crun PRIVATE /MANIFEST:NO)   # the manifest is in crun.rc
endif()

if(CRUN_TEST_TOOLS)
    add_executable(fakessh fakessh.cpp)
    target_compile_definitions(fakessh PRIVATE UNICODE _UNICODE)
    target_link_libraries(fakessh PRIVATE shell32)
    if(MINGW)
        target_link_options(fakessh PRIVATE -static)
    endif()
endif()
