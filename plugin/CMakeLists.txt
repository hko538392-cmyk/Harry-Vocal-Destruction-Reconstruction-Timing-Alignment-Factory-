# HVDA Editor (ARA, AU + VST3) and HVDA Editor for Logic (non-ARA auto-capture, AU + VST3).
# HVDA Live (stub, AU + VST3) is only built with -DHVDA_BUILD_LIVE=ON (default OFF: placeholder, not shipped).
# IDs, codes and buses are pinned by the global constraints; never derive them from the bundle ID.
# The framework-free core (plugin/core) is added by the top-level CMakeLists in every config.

juce_set_ara_sdk_path("${CMAKE_SOURCE_DIR}/third_party/ARA_SDK")

option(HVDA_BUILD_LIVE "Also build the HVDA Live placeholder plugin (not part of the shipped set)" OFF)
option(HVDA_DEBUG_HOOKS "Editor debug buttons for host testing (edit first notes, corrupt next store)" OFF)
option(HVDA_DEBUG_CORRUPT_NEXT_STORE
       "Host-testing hook: corrupt the next ARA store when HVDA_DEBUG_CORRUPT_NEXT_STORE=1 is set or the marker file exists"
       OFF)

set(HVDA_COMPANY "Harry Vocal Destruction Agency")

juce_add_plugin(HvdaEditor
  VERSION "${PROJECT_VERSION}"
  COMPANY_NAME "${HVDA_COMPANY}"
  PRODUCT_NAME "HVDA Editor"
  BUNDLE_ID com.hvda.editor
  PLUGIN_MANUFACTURER_CODE Hvda
  PLUGIN_CODE Hved
  FORMATS AU VST3
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  NEEDS_MIDI_OUTPUT FALSE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS FALSE
  COPY_PLUGIN_AFTER_BUILD FALSE
  AU_MAIN_TYPE kAudioUnitType_Effect
  VST3_CATEGORIES Fx
  IS_ARA_EFFECT TRUE
  ARA_FACTORY_ID "\"com.hvda.editor.ara.factory\""
  ARA_DOCUMENT_ARCHIVE_ID "\"com.hvda.editor.ara.archive.v1\""
  # ARA has no separate "pitch" content type: pitch is carried by the notes' frequency field.
  ARA_ANALYSIS_TYPES kARAContentTypeNotes
  ARA_TRANSFORMATION_FLAGS kARAPlaybackTransformationTimestretch)

target_sources(HvdaEditor PRIVATE
  editor/PluginProcessor.cpp
  editor/DocumentController.cpp
  editor/PlaybackRenderer.cpp
  editor/EditorRenderer.cpp
  editor/EditorView.cpp)

if(HVDA_BUILD_LIVE)
  juce_add_plugin(HvdaLive
    VERSION "${PROJECT_VERSION}"
    COMPANY_NAME "${HVDA_COMPANY}"
    PRODUCT_NAME "HVDA Live"
    BUNDLE_ID com.hvda.live
    PLUGIN_MANUFACTURER_CODE Hvda
    PLUGIN_CODE Hvlv
    FORMATS AU VST3
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    NEEDS_MIDI_OUTPUT FALSE
    IS_MIDI_EFFECT FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    COPY_PLUGIN_AFTER_BUILD FALSE
    AU_MAIN_TYPE kAudioUnitType_Effect
    VST3_CATEGORIES Fx)

  target_sources(HvdaLive PRIVATE live/PluginProcessor.cpp)
endif()

# HVDA Editor for Logic: native Logic Pro hosts AUs out of process, where ARA is unavailable, so this
# separate plug-in captures the track on first playback instead (CaptureEngine, plugin/core) and shares
# ControllerCore / the Workspace with the ARA version. Installs alongside it. IDs pinned (task 14b); the
# display name may change. JUCE's default AU resourceUsage is kept (file read / write out of process).
juce_add_plugin(HvdaLogic
  VERSION "${PROJECT_VERSION}"
  COMPANY_NAME "${HVDA_COMPANY}"
  PRODUCT_NAME "HVDA Editor for Logic"
  BUNDLE_ID com.hvda.editor.logic
  PLUGIN_MANUFACTURER_CODE Hvda
  PLUGIN_CODE Hvlg
  FORMATS AU VST3
  IS_SYNTH FALSE
  NEEDS_MIDI_INPUT FALSE
  NEEDS_MIDI_OUTPUT FALSE
  IS_MIDI_EFFECT FALSE
  EDITOR_WANTS_KEYBOARD_FOCUS FALSE
  COPY_PLUGIN_AFTER_BUILD FALSE
  AU_MAIN_TYPE kAudioUnitType_Effect
  VST3_CATEGORIES Fx
  IS_ARA_EFFECT FALSE)

target_sources(HvdaLogic PRIVATE logic/LogicProcessor.cpp logic/LogicEditor.cpp)

set(hvda_plugin_targets HvdaEditor HvdaLogic)
if(HVDA_BUILD_LIVE)
  list(APPEND hvda_plugin_targets HvdaLive)
endif()
foreach(t ${hvda_plugin_targets})
  target_compile_definitions(${t} PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0)
  # (JUCE's recommended warning flags are not used: they flag the hvda headers' exact float compares.)
  target_link_libraries(${t}
    PRIVATE juce::juce_audio_utils
    PUBLIC juce::juce_recommended_config_flags)
endforeach()

target_link_libraries(HvdaEditor PRIVATE hvda_plugin_core hvda_ui_juce)
target_link_libraries(HvdaLogic PRIVATE hvda_plugin_core hvda_logic_ui hvda_ui_juce)
# ARA SDK 2.2 vs JUCE 8.0.17/9.0.7 file-name shim (see plugin/ara_compat/.../ARAChannelFormat.cpp).
target_include_directories(HvdaEditor PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/ara_compat")
target_compile_definitions(HvdaEditor PUBLIC
  HVDA_DEBUG_HOOKS=$<BOOL:${HVDA_DEBUG_HOOKS}>
  HVDA_DEBUG_CORRUPT_NEXT_STORE=$<BOOL:${HVDA_DEBUG_CORRUPT_NEXT_STORE}>)

# Post-build ad-hoc signature on every bundle (hosts and auval reject unsigned arm64 plug-ins).
foreach(t HvdaEditor_AU HvdaEditor_VST3 HvdaLive_AU HvdaLive_VST3 HvdaLogic_AU HvdaLogic_VST3)
  if(TARGET ${t})
    add_custom_command(TARGET ${t} POST_BUILD
      COMMAND codesign --force --sign - "$<TARGET_BUNDLE_DIR:${t}>"
      COMMENT "Ad-hoc signing ${t}"
      VERBATIM)
  endif()
endforeach()
