# libakwwise -- Enter the Gungeon's Wwise 2017.2 stand-in (standin/README.md):
# every CSharp_* export of the Unity integration, a runtime bank interpreter
# and AAudio output. The APK carries it as libakwwise.so; the native-libs
# recipe step installs it into the game as libAkSoundEngine.so (game.json
# "nativeLibraries"). The sources are a copy of the standalone wwise-standin
# project, kept whole so it can be refreshed from there.
set(AKSTANDIN_TARGET akwwise)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/standin ${CMAKE_CURRENT_BINARY_DIR}/standin)
