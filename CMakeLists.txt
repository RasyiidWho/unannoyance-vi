add_library(unannoyance SHARED src/plugin.cpp)
target_link_libraries(unannoyance PRIVATE vise::sdk_cpp)
target_compile_features(unannoyance PRIVATE cxx_std_20)

set_target_properties(unannoyance PROPERTIES
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "unannoyance"
    SUFFIX ".asi"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/plugins"
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
)

add_custom_command(TARGET unannoyance POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/unannoyance.default.ini"
        "$<TARGET_FILE_DIR:unannoyance>/unannoyance.default.ini"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/unannoyance.recommended.ini"
        "$<TARGET_FILE_DIR:unannoyance>/unannoyance.recommended.ini"
)

if(MSVC)
    target_compile_options(unannoyance PRIVATE /W4 /WX /permissive- /utf-8)
elseif(MINGW)
    target_compile_options(unannoyance PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_link_options(unannoyance PRIVATE -static -static-libgcc -static-libstdc++)
else()
    target_compile_options(unannoyance PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
