cmake_minimum_required(VERSION 3.28)
project(shared_math LANGUAGES CXX)
add_library(shared_math SHARED src/shared_math.cpp)
target_include_directories(shared_math PUBLIC include)
target_compile_features(shared_math PUBLIC cxx_std_17)
target_compile_definitions(shared_math PRIVATE SHARED_MATH_BUILDING)
set_target_properties(shared_math PROPERTIES
    MACOSX_RPATH ON
    INSTALL_NAME_DIR "@rpath"
)
