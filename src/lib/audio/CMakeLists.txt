# SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
# SPDX-License-Identifier: MIT

if(WIN32)
  set(PLATFORM_CODE win32/WasapiAudioPlayer.cpp win32/WasapiAudioPlayer.h)
elseif(APPLE)
  set(PLATFORM_CODE macos/OSXAudioCapture.h macos/OSXAudioCapture.mm)
  set_source_files_properties(macos/OSXAudioCapture.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()

add_library(audio STATIC ${PLATFORM_CODE}
  Audio.cpp
  Audio.h
  AudioJitterBuffer.cpp
  AudioJitterBuffer.h
)

target_link_libraries(audio PUBLIC common base)

if(WIN32)
  target_link_libraries(audio PRIVATE ole32 avrt)
elseif(APPLE)
  find_library(lib_CoreAudio CoreAudio REQUIRED)
  find_library(lib_AudioFoundation Foundation REQUIRED)
  target_link_libraries(audio PRIVATE ${lib_CoreAudio} ${lib_AudioFoundation})
endif()
