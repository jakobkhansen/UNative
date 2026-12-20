# libwwise2017 -- a stand-in for the Wwise 2017.2 sound engine as games built
# with its Unity integration call it: every CSharp_* export, a runtime
# interpreter for the game's own sound banks and AAudio output (see
# standin/README.md). Nothing in it is about one game. The APK carries it as
# libwwise2017.so; a game lists it in game.json "nativeLibraries" with
# installAs libAkSoundEngine.so, and the native-libs step installs it. The
# sources are a copy of the standalone wwise-standin project, kept whole so it
# can be refreshed from there.
set(AKSTANDIN_TARGET wwise2017)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/standin ${CMAKE_CURRENT_BINARY_DIR}/standin)
