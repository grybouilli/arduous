cmake_minimum_required(VERSION 3.21.0)

project(arduous
    VERSION 1.0.0
    DESCRIPTION "A pack of programs to run neural audio DSPs"
    HOMEPAGE_URL "https://github.com/grybouilli/arduous"
    LANGUAGES CXX C
)

option(ARDUOUS_AS_HEADER_ONLY "To set on when fetching and needing only headers" OFF)
set(CMAKE_CXX_STANDARD 23)

include(cmake/FetchFetchContent.cmake)
include(cmake/Fetch_ort_utils.cmake)
include(cmake/Fetch_nlohmann_json.cmake)
include(cmake/Fetch_cxxopts.cmake)
include(cmake/Fetch_sndfile_wrapper.cmake)
include(cmake/App_factory.cmake)

if(NOT ARDUOUS_AS_HEADER_ONLY)
    arduous_create_new_app(offline_inferences OfflineInferenceApp offline_inferences_app)
    arduous_create_new_app(get_embedded_ctx GetEmbeddedCtxModelApp get_embedded_ctx_model_app)
endif()

add_library(${PROJECT_NAME} SHARED src/apps/offline_inferences_app.cpp src/utils/json_utils.cpp src/utils/audio_utils.cpp)
target_include_directories(${PROJECT_NAME}
    PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/include>
)
target_link_libraries(${PROJECT_NAME}
    PUBLIC ort_utils
    PUBLIC nlohmann_json::nlohmann_json
    PRIVATE sndfile_wrapper
    PUBLIC cxxopts::cxxopts
)
