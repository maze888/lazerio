cmake_minimum_required(VERSION 3.15)

project(lazerio C)

# 빌드 시 커맨드라인 출력 상세화
# set(CMAKE_VERBOSE_MAKEFILE ON)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

# 정적 링크 우선 검색 설정
set(CMAKE_FIND_LIBRARY_SUFFIXES ".a" ".so")

# tags 생성 활성화(e.g. ctags)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE)
    # 선택 가능 항목: Debug / Release / Profile
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Choose the type of build" FORCE)
endif()

# 프로젝트 전체에 적용
add_compile_definitions(_XOPEN_SOURCE=500)

# =============================================================================
# 1. 소스 파일 수집 (GLOB)
# =============================================================================
file(GLOB CORE_SRC_FILES "${PROJECT_SOURCE_DIR}/src/*.c")
file(GLOB EX_SRC_FILES   "${PROJECT_SOURCE_DIR}/examples/*.c")

# =============================================================================
# 2. 타겟 생성 (라이브러리 및 example 개별 실행 파일)
# =============================================================================
# 핵심 네트워크 프레임워크 정적 라이브러리
add_library(${PROJECT_NAME} STATIC ${CORE_SRC_FILES})

# example 내의 각 .c 파일을 개별 실행 파일로 생성
set(EXAMPLE_TARGETS "")
foreach(EX_SRC ${EX_SRC_FILES})
    # 파일 경로에서 확장자를 제외한 파일명 추출 (예: example/server.c -> server)
    get_filename_component(EX_NAME ${EX_SRC} NAME_WE)
    
    add_executable(${EX_NAME} ${EX_SRC})
    list(APPEND EXAMPLE_TARGETS ${EX_NAME})

    # 출력 디렉토리 설정
    set_target_properties(${EX_NAME} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/${CMAKE_BUILD_TYPE}"
    )

    # 매크로, 인클루드 경로, 라이브러리 링크 설정
    target_compile_definitions(${EX_NAME} PRIVATE _GNU_SOURCE)
    target_include_directories(${EX_NAME} PRIVATE ${PROJECT_SOURCE_DIR}/include)
    target_link_libraries(${EX_NAME} PRIVATE ${PROJECT_NAME})
endforeach()

# 정적 라이브러리 출력 디렉토리 설정
set_target_properties(${PROJECT_NAME} PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib/${CMAKE_BUILD_TYPE}"
)

# =============================================================================
# 3. 공통 매크로 정의 및 인클루드 경로 설정 (라이브러리 타겟)
# =============================================================================
target_compile_definitions(${PROJECT_NAME} PRIVATE _GNU_SOURCE)
target_include_directories(${PROJECT_NAME}
    PUBLIC ${PROJECT_SOURCE_DIR}/include
)

# =============================================================================
# 4. 빌드 타입별 최적화 및 디버그 설정 (Release / Profile / Debug)
# =============================================================================
set(ALL_TARGETS ${PROJECT_NAME} ${EXAMPLE_TARGETS})

if(CMAKE_BUILD_TYPE STREQUAL "Release")
    foreach(TARGET_NAME ${ALL_TARGETS})
        set_target_properties(${TARGET_NAME} PROPERTIES INTERPROCEDURAL_OPTIMIZATION TRUE)
        target_compile_options(${TARGET_NAME} PRIVATE -O3 -march=native)
    endforeach()

elseif(CMAKE_BUILD_TYPE STREQUAL "Profile")
    foreach(TARGET_NAME ${ALL_TARGETS})
        set_target_properties(${TARGET_NAME} PROPERTIES INTERPROCEDURAL_OPTIMIZATION TRUE)
        target_compile_options(${TARGET_NAME} PRIVATE -O3 -march=native -g -fno-omit-frame-pointer)
    endforeach()

elseif(CMAKE_BUILD_TYPE STREQUAL "Debug")
    foreach(TARGET_NAME ${ALL_TARGETS})
        target_compile_options(${TARGET_NAME} PRIVATE -fsanitize=address -g)
        target_link_options(${TARGET_NAME} PRIVATE -fsanitize=address)
    endforeach()
endif()

# =============================================================================
# 5. 의존성 링크 (핵심 라이브러리)
# =============================================================================
target_link_libraries(${PROJECT_NAME} PUBLIC uring)

# =============================================================================
# 6. 시스템 설치 설정 (make install)
# =============================================================================
include(GNUInstallDirs)

# 1) liblazerio.a 라이브러리 파일 설치
install(TARGETS ${PROJECT_NAME}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)

# 2) include 디렉토리 내의 모든 헤더(.h) 파일 설치
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/lazerio
    FILES_MATCHING PATTERN "*.h"
)
