# cold.cmake - compile the cold sources so their calls never need linker stubs.
#
# Included at the end of project() through CMAKE_PROJECT_INCLUDE (written into
# the initial CMakeCache by the vracer Makefile).  The image links .coldcode
# with (NOLOAD): the section must stay NOBITS so the pico-sdk's objcopy does
# not put it in the .um2.  A call from the cold code at 0x11610000 to SRAM at
# 0x20000000 is more than a Thumb bl can reach, so the linker would add a
# branch stub *inside .coldcode* and turn the section into PROGBITS.  With
# -mlong-calls those calls are indirect and no stub is needed; the extraction
# link (cold_extract.ld) still gets the code as PROGBITS for the CODE file.
#
# The cold code is compiled -O2, not -Os: it lives in PSRAM, so its size costs
# nothing there, and every byte it keeps out of SRAM is the point.
#
# Task 102: in the VR_SOUND build, z80.c, fm.c and zsnd.c are cold too.  Their
# direct calls (e.g. zsnd's memset) cross from the PSRAM window to SRAM, so
# -mlong-calls is required exactly as for the other cold sources.
function(vr_cold_flags)
  set(cold "")
  foreach(s IN LISTS UVM2_GAME_SRCS)
    get_filename_component(n "${s}" NAME)
    if(n STREQUAL "m68kops.c" OR
       n STREQUAL "main.c" OR n STREQUAL "cold.c" OR
       n STREQUAL "z80.c" OR n STREQUAL "fm.c" OR n STREQUAL "zsnd.c")
      list(APPEND cold "${s}")
    endif()
  endforeach()
  # The SDK sources are added by uvm2_pico.cmake directly, not through
  # UVM2_GAME_SRCS, so name them from UVM2_SDK_DIR.
  foreach(n uvm2_wizard.c uvm2_options.c uvm2_svc.c uvm2_config.c)
    list(APPEND cold "${UVM2_SDK_DIR}/${n}")
  endforeach()
  if(cold)
    set_source_files_properties(${cold} PROPERTIES
      COMPILE_OPTIONS "-O2;-mlong-calls")
  endif()
  # Task 102: only the VR_SOUND target asks for unreferenced sections to be
  # dropped and for fprintf to be wrapped; the Z80's invalid-opcode paths call
  # fprintf, which would otherwise pull vfprintf and malloc into SRAM.  A
  # global linker flag would also hit the pico-sdk's boot-stage2 sub-build,
  # which has no roots to keep.
  if(VR_SOUND_BUILD)
    target_link_options(${UVM2_NAME} PRIVATE
      -Wl,--gc-sections -Wl,--wrap=fprintf)
  endif()
endfunction()

cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL vr_cold_flags)
