cmake_minimum_required(VERSION 3.16)
project(walkman-transfer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_CXX_FLAGS_RELEASE "-Os -DNDEBUG -ffunction-sections -fdata-sections")
set(CMAKE_EXE_LINKER_FLAGS_RELEASE "-Wl,--gc-sections -Wl,-O1 -s")

find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_executable(walkman-transfer src/main.cpp)
target_link_libraries(walkman-transfer PRIVATE Qt6::Widgets)

install(TARGETS walkman-transfer RUNTIME DESTINATION bin)
install(FILES packaging/walkman-transfer.desktop DESTINATION share/applications)
install(FILES packaging/walkman-transfer.svg DESTINATION share/icons/hicolor/scalable/apps)
install(FILES icons/sun.svg icons/moon.svg DESTINATION share/walkman-transfer/icons)
