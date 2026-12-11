// Compatibility shim. JUCE's juce_audio_plugin_client_ARA.cpp (8.0.17 and 9.0.7) includes
// <ARA_Library/Utilities/ARAChannelFormat.cpp>, the ARA SDK 2.3 name of what ARA SDK 2.2 (the version
// pinned in third_party/ARA_SDK) calls ARAChannelArrangement.cpp. ARAPlug.cpp 2.2 needs exactly the
// ChannelArrangement definitions, so this file compiles them under the name JUCE expects. Remove it
// when the ARA SDK submodule moves to 2.3+.
#include <ARA_Library/Utilities/ARAChannelArrangement.cpp>
