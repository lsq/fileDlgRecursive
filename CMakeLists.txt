cmake_minimum_required(VERSION 3.20)
project(FileDlgRecursive LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
    # CMake 默认带 /EHsc /GR；DLL 要关闭，所以先清掉，demo/test 再显式加回
    string(REGEX REPLACE "/EH[a-z-]+" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(REGEX REPLACE "/GR-?" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

if(NOT WIN32)
    message(FATAL_ERROR "This project only supports Windows.")
endif()

# ---------- DLL ----------
add_library(FileDlgRecursive SHARED src/FileDlgRecursive.cpp)
target_include_directories(FileDlgRecursive PUBLIC include)
target_include_directories(FileDlgRecursive PRIVATE src)
target_compile_definitions(FileDlgRecursive PRIVATE
    FDR_BUILD_DLL UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
    _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(FileDlgRecursive PRIVATE ole32 shell32 comctl32 user32 uuid)

# ---------- Demo ----------
add_executable(FileDlgDemo demo/demo.cpp)
target_link_libraries(FileDlgDemo PRIVATE FileDlgRecursive)
target_compile_definitions(FileDlgDemo PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)

# ---------- Tests ----------
add_executable(FileDlgTest test/thread_test.cpp)
target_link_libraries(FileDlgTest PRIVATE FileDlgRecursive ole32)
target_compile_definitions(FileDlgTest PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
enable_testing()
add_test(NAME thread_safety COMMAND FileDlgTest)

add_executable(ContainersTest test/containers_test.cpp)
target_include_directories(ContainersTest PRIVATE src)
add_test(NAME containers COMMAND ContainersTest)

if(MSVC)
    foreach(t FileDlgRecursive FileDlgDemo FileDlgTest ContainersTest)
        target_compile_options(${t} PRIVATE /W4 /utf-8 /permissive-)
        # 静态 CRT，目标机器免装 VC++ 运行库
        set_property(TARGET ${t} PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endforeach()

    # DLL：C 风格 C++ —— 无异常、无 RTTI、无 STL，体积优先
    target_compile_options(FileDlgRecursive PRIVATE
        /EHs-c- /GR- /Gy /Gw
        $<$<CONFIG:Release>:/O1 /GL>)
    target_compile_definitions(FileDlgRecursive PRIVATE _HAS_EXCEPTIONS=0)
    target_link_options(FileDlgRecursive PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>)

    # demo / 测试：普通 C++
    foreach(t FileDlgDemo FileDlgTest ContainersTest)
        target_compile_options(${t} PRIVATE /EHsc /GR $<$<CONFIG:Release>:/O2>)
    endforeach()
    target_link_options(FileDlgDemo PRIVATE /SUBSYSTEM:CONSOLE)
    target_link_options(FileDlgTest PRIVATE /SUBSYSTEM:CONSOLE)
else()
    target_compile_options(FileDlgRecursive PRIVATE -Wall -Wextra -finput-charset=UTF-8 -fno-exceptions -fno-rtti)
    target_link_options(FileDlgRecursive PRIVATE -static -static-libgcc -static-libstdc++)
    target_link_options(FileDlgDemo PRIVATE -municode)
    target_link_options(FileDlgTest PRIVATE -municode)
endif()
