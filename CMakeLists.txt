cmake_minimum_required(VERSION 3.21)
project(SplitFrame VERSION 0.5.5 LANGUAGES CXX)
if(NOT WIN32 OR NOT MSVC)
  message(FATAL_ERROR "Mirage requires Windows and MSVC with a recent Windows SDK.")
endif()
add_executable(Mirage src/main.cpp)
target_compile_features(Mirage PRIVATE cxx_std_20)
target_compile_definitions(Mirage PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(Mirage PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(Mirage PRIVATE d3d11 dxgi d3dcompiler windowsapp user32 setupapi gdi32 winmm shell32)
enable_testing()
add_test(NAME mirage_warp_motion COMMAND Mirage --self-test --warp)
set_tests_properties(mirage_warp_motion PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_benchmark COMMAND Mirage --benchmark --warp --width 128 --height 96)
set_tests_properties(mirage_warp_benchmark PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_balanced COMMAND Mirage --self-test --warp --quality 1)
add_test(NAME mirage_warp_quality COMMAND Mirage --self-test --warp --quality 2)
set_tests_properties(mirage_warp_balanced mirage_warp_quality PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_downscale COMMAND Mirage --scale-test --warp)
set_tests_properties(mirage_warp_downscale PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_compare COMMAND Mirage --compare --warp --width 128 --height 96)
set_tests_properties(mirage_warp_compare PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_fabric COMMAND Mirage --fabric-benchmark --warp --width 160 --height 96)
set_tests_properties(mirage_warp_fabric PROPERTIES TIMEOUT 90)

add_executable(MirageTestSource src/test_source.cpp)
target_compile_features(MirageTestSource PRIVATE cxx_std_20)
target_compile_definitions(MirageTestSource PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(MirageTestSource PRIVATE /W4 /EHsc /utf-8)
target_link_libraries(MirageTestSource PRIVATE d3d11 dxgi user32 winmm)

add_test(NAME mirage_warp_output_buffers COMMAND Mirage --output-buffer-test --warp)
set_tests_properties(mirage_warp_output_buffers PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_post COMMAND Mirage --post-test --warp)
add_test(NAME mirage_warp_triple_benchmark COMMAND Mirage --benchmark --warp --width 128 --height 96 --multiplier 3)
set_tests_properties(mirage_warp_post mirage_warp_triple_benchmark PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_cpu_motion COMMAND Mirage --motion-test --warp)
set_tests_properties(mirage_warp_cpu_motion PROPERTIES TIMEOUT 90)
add_test(NAME mirage_warp_quad_benchmark COMMAND Mirage --benchmark --warp --width 128 --height 96 --multiplier 4)
set_tests_properties(mirage_warp_quad_benchmark PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_fermi_cache_benchmark COMMAND Mirage --benchmark --warp --width 128 --height 96 --fermi-cache)
set_tests_properties(mirage_warp_fermi_cache_benchmark PROPERTIES TIMEOUT 90)

add_test(NAME mirage_warp_fermi_native_pool COMMAND Mirage --native-test --warp)
set_tests_properties(mirage_warp_fermi_native_pool PROPERTIES TIMEOUT 90)

# Two-GPU ray tracing experiment. Scene and BVH come from the author's ZERO RT.
add_executable(ZeroLink zero/zero_link.cpp)
target_compile_features(ZeroLink PRIVATE cxx_std_20)
target_compile_definitions(ZeroLink PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(ZeroLink PRIVATE /W4 /EHsc /utf-8 /arch:AVX2)
target_link_libraries(ZeroLink PRIVATE d3d11 dxgi d3dcompiler user32 gdi32)
add_test(NAME zero_link_warp COMMAND ZeroLink --warp --test --width 960 --height 540 --trace-height 270)
set_tests_properties(zero_link_warp PROPERTIES TIMEOUT 120)
