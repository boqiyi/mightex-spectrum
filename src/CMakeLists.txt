cmake_minimum_required(VERSION 3.23)
project(MightexSpectrum VERSION 1.2 LANGUAGES C RC)

if(NOT MSVC)
  message(FATAL_ERROR "Build with MSVC and the Windows SDK.")
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(spectrum WIN32 main.c camera.c calibration.c calibration_dialog.c analysis.c plot.c cursor.c layout.c settings.c theme.c output.c xlsx.c command.c notify.c app.rc)
target_compile_options(spectrum PRIVATE $<$<COMPILE_LANGUAGE:C>:/W4 /utf-8>)
target_compile_definitions(spectrum PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_options(spectrum PRIVATE /MANIFEST:NO)
target_link_libraries(spectrum PRIVATE user32 gdi32 msimg32 comctl32 comdlg32 setupapi cfgmgr32 shell32 ole32 runtimeobject propsys uuid dwmapi mincore)

install(TARGETS spectrum RUNTIME DESTINATION .)

include(CTest)
if(BUILD_TESTING)
  add_executable(spectrum_checks checks.c calibration.c analysis.c plot.c cursor.c layout.c settings.c theme.c output.c xlsx.c)
  target_compile_options(spectrum_checks PRIVATE /W4 /utf-8)
  target_compile_definitions(spectrum_checks PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
  target_link_libraries(spectrum_checks PRIVATE user32 gdi32 msimg32 comctl32 dwmapi mincore)
  add_test(NAME spectrum_checks COMMAND spectrum_checks)
endif()
