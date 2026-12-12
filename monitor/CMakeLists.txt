cmake_minimum_required(VERSION 3.21)
project(FarmMonitor VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_executable(FarmMonitor WIN32
    src/main.cpp
    src/farm.h
    src/farm.cpp
    src/mainwindow.h
    src/mainwindow.cpp
    src/pcstats.h
    src/pcstats.cpp
)
target_link_libraries(FarmMonitor PRIVATE Qt6::Widgets)
if(WIN32)
    target_link_libraries(FarmMonitor PRIVATE pdh)
endif()
if(MINGW)
    target_link_options(FarmMonitor PRIVATE -static-libgcc -static-libstdc++)
endif()
