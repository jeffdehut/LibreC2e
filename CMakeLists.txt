cmake_minimum_required(VERSION 3.5)
project(openc2e)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(SRC "${CMAKE_CURRENT_SOURCE_DIR}")
set(BIN "${CMAKE_CURRENT_BINARY_DIR}")
set(GEN "${BIN}/generated")

list(APPEND CMAKE_MODULE_PATH "${SRC}/cmake")
if(EMSCRIPTEN)
	list(APPEND CMAKE_MODULE_PATH "${SRC}/cmake/emscripten")
endif()

if (NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING
		"The type of build to perform. Valid values are: RelWithDebInfo (default), Debug, Release, MinSizeRel" FORCE)
endif()

if(NOT BUILD_SHARED_LIBS)
	set(BUILD_SHARED_LIBS "FALSE" CACHE STRING "" FORCE)
endif()

if(WINDOWS AND NOT BUILD_SHARED_LIBS)
	set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

include(CheckCXXSourceCompiles)
if(NOT (WIN32 OR EMSCRIPTEN))
	set(CMAKE_REQUIRED_FLAGS "-fsanitize=address")
	check_cxx_source_compiles("int main(int, char**) { return 0; }" have_fsanitize_address)
	unset(CMAKE_REQUIRED_FLAGS) # only for this check, not the libraries' checks after it
	if(have_fsanitize_address)
		string(APPEND CMAKE_CXX_FLAGS " -fsanitize=address")
	endif()
endif()

if(APPLE)
	enable_language(OBJC)
endif()

option(OPENC2E_USE_SERIALIZATION "Build the experimental serialization code" OFF)
option(OPENC2E_PROFILE_ALLOCATION "Collect allocation profile stats for DBG: SIZO" OFF)
if (OPENC2E_PROFILE_ALLOCATION)
	add_definitions("-DPROFILE_ALLOCATION_COUNT -DPROFILE_ALLOCATION_THREAD_SAFE")
endif()

# Turn off warnings for external dependencies
set(original_c_flags "${CMAKE_C_FLAGS}")
set(original_cxx_flags "${CMAKE_CXX_FLAGS}")
if (MSVC)
	string(REGEX REPLACE "/W[^ ]+" "" CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")
	string(REGEX REPLACE "/W[^ ]+" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
	string(APPEND CMAKE_C_FLAGS " /w")
	string(APPEND CMAKE_CXX_FLAGS " /w")
else()
string(REGEX REPLACE "-W[^ ]+" "" CMAKE_C_FLAGS "${CMAKE_C_FLAGS}")
string(REGEX REPLACE "-W[^ ]+" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
	string(APPEND CMAKE_C_FLAGS " -w")
	string(APPEND CMAKE_CXX_FLAGS " -w")
endif()

# Find / include dependencies
find_package(Python REQUIRED)
if(WIN32)
	add_subdirectory(externals/zlib EXCLUDE_FROM_ALL)
else()
	find_package(ZLIB REQUIRED)
endif()

# Linux uses the system's SDL3 unless asked to build the bundled one into the program (for
# builds that run without SDL3 installed)
option(OPENC2E_BUNDLED_SDL3 "Build the bundled SDL3 instead of using the system's" OFF)
if(WIN32 OR APPLE OR OPENC2E_BUNDLED_SDL3)
	add_subdirectory(externals/SDL3 EXCLUDE_FROM_ALL)
else()
	find_package(SDL3 REQUIRED)
endif()
set(SDLMIXER_AIFF OFF)
set(SDLMIXER_AU OFF)
set(SDLMIXER_FLAC OFF)
set(SDLMIXER_GME OFF)
set(SDLMIXER_MIDI OFF) # TODO
set(SDLMIXER_MOD OFF)
set(SDLMIXER_MP3 OFF)
set(SDLMIXER_OPUS OFF)
set(SDLMIXER_VOC OFF)
set(SDLMIXER_VORBIS_STB OFF)
set(SDLMIXER_VORBIS_VORBISFILE OFF)
set(SDLMIXER_WAVPACK OFF)
add_subdirectory(externals/SDL3_mixer EXCLUDE_FROM_ALL)
add_subdirectory(externals/SDL3_native_midi EXCLUDE_FROM_ALL)

if (OPENC2E_USE_SERIALIZATION)
	find_package(Boost 1.34.0 COMPONENTS serialization REQUIRED)
endif()

add_subdirectory(externals/cxxopts EXCLUDE_FROM_ALL)
add_subdirectory(externals/fmt EXCLUDE_FROM_ALL)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE) # fix 'mismatch detected for RuntimeLibrary'
set(INSTALL_GTEST OFF)
add_subdirectory(externals/googletest EXCLUDE_FROM_ALL)
add_subdirectory(externals/imgui EXCLUDE_FROM_ALL)
add_subdirectory(externals/nativefiledialog EXCLUDE_FROM_ALL)

# turn warnings back on
set(CMAKE_C_FLAGS "${original_c_flags}")
set(CMAKE_CXX_FLAGS "${original_cxx_flags}")

# Pass flags to the compiler
if(WIN32)
	add_compile_definitions("NOMINMAX")
endif()
if (CMAKE_CXX_COMPILER_ID MATCHES "(Clang|GNU)")
	add_compile_options(-Wextra -Wall -Wno-conversion)
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# make sure assert() works
string(REPLACE "/DNDEBUG" "" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")
string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_RELWITHDEBINFO "${CMAKE_CXX_FLAGS_RELWITHDEBINFO}")

find_package(Threads REQUIRED) # stupid GCC needs explicit flags to use std::thread
link_libraries(Threads::Threads)

include_directories(BEFORE
	${SRC}/src
)

# Targets
add_library(openc2e-common OBJECT
	src/common/audio/AudioBackend.cpp
	src/common/audio/NullAudioBackend.cpp
	src/common/backend/Backend.cpp
	src/common/backend/NullBackend.cpp
	src/common/io/FileReader.cpp
	src/common/io/FileWriter.cpp
	src/common/io/SpanReader.cpp
	src/common/io/StringWriter.cpp
	src/common/io/VectorWriter.cpp
	src/common/ioutil/Getline.cpp
	src/common/ioutil/Scanf.cpp
	src/common/render/RenderItem.cpp
	src/common/render/RenderSystem.cpp
	src/common/case_insensitive_filesystem.cpp
	src/common/creaturesImage.cpp
	src/common/encoding.cpp
	src/common/mappedfile.cpp
	src/common/NumericCast.cpp
	src/common/readfile.cpp
	src/common/Random.cpp
	src/common/userlocale.cpp
	src/common/WindowsRegistry.cpp
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
	target_compile_options(openc2e-common BEFORE PRIVATE -Wconversion -Wsign-conversion -Wsign-compare)
endif()
target_link_libraries(openc2e-common
	PUBLIC fmt
	PRIVATE "$<$<PLATFORM_ID:Darwin>:-framework Foundation>"
)

add_executable(test_common
	src/common/io/FileIOTest.cpp
	src/common/io/SpanReaderTest.cpp
	src/common/io/StringWriterTest.cpp
	src/common/io/VectorWriterTest.cpp
	src/common/ioutil/GetlineTest.cpp
	src/common/ioutil/ScanfTest.cpp
	src/common/math/ModularArithmeticTest.cpp
	src/common/slotmap/DenseSlotMapTest.cpp
	src/common/DemangleTest.cpp
	src/common/EncodingTest.cpp
	src/common/EndsWithTest.cpp
	src/common/NumericCastTest.cpp
	src/common/WildcardMatchTest.cpp
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
	target_compile_options(test_common BEFORE PRIVATE -Wconversion -Wsign-conversion -Wsign-compare)
endif()
target_link_libraries(test_common openc2e-common gtest_main)

add_library(openc2e-fileformats STATIC
	src/fileformats/attFile.cpp
	src/fileformats/blkImage.cpp
	src/fileformats/bmpImage.cpp
	src/fileformats/caoslexer.cpp
	src/fileformats/caostoken.cpp
	src/fileformats/catalogueFile.cpp
	src/fileformats/cfgFile.cpp
	src/fileformats/charsetdta.cpp
	src/fileformats/c1cobfile.cpp
	src/fileformats/c1defaultpalette.cpp
	src/fileformats/c16Image.cpp
	src/fileformats/c2cobfile.cpp
	src/fileformats/genomeFile.cpp
	src/fileformats/hedfile.cpp
	src/fileformats/MFCReader.cpp
	src/fileformats/MFCWriter.cpp
	src/fileformats/mngfile.cpp
	src/fileformats/mngparser.cpp
	src/fileformats/paletteFile.cpp
	src/fileformats/peFile.cpp
	src/fileformats/pngImage.cpp
	src/fileformats/PrayFileReader.cpp
	src/fileformats/PrayFileWriter.cpp
	src/fileformats/PraySourceParser.cpp
	src/fileformats/s16Image.cpp
	src/fileformats/sprImage.cpp
	src/fileformats/strFile.cpp
	src/fileformats/verticalbarFile.cpp
	src/fileformats/ImageUtils.cpp
	src/fileformats/sfc/EXPFile.cpp
	src/fileformats/sfc/SFCFile.cpp
	src/fileformats/sfc/SFCFileV2.cpp
)
target_include_directories(openc2e-fileformats PRIVATE src/fileformats)
target_link_libraries(openc2e-fileformats
	PUBLIC openc2e-common
	PRIVATE ZLIB::ZLIB
)

add_executable(test_fileformats
	src/fileformats/tests/CaosLexerTest.cpp
	src/fileformats/tests/CatalogueFileTest.cpp
	src/fileformats/tests/CfgFileTest.cpp
	src/fileformats/tests/MngTest.cpp
	src/fileformats/tests/PrayTest.cpp
	src/fileformats/tests/SfcV2Test.cpp
	src/fileformats/tests/SprFileTest.cpp
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
	target_compile_options(test_fileformats BEFORE PRIVATE -Wconversion -Wsign-conversion -Wsign-compare)
endif()
target_link_libraries(test_fileformats openc2e-fileformats gtest_main)

add_library(openc2e-mngmusic STATIC
	src/libmngmusic/MNGMusic.cpp
)
target_link_libraries(openc2e-mngmusic PRIVATE openc2e-fileformats)

add_library(openc2e_sdlbackend OBJECT
	src/sdlbackend/SDLBackend.cpp
	src/sdlbackend/SDLTouch.cpp
	src/sdlbackend/SDLMixerBackend.cpp
)
target_link_libraries(openc2e_sdlbackend
	PUBLIC
		openc2e-common
		imgui
		SDL3::SDL3
	PRIVATE
		SDL3_mixer::SDL3_mixer
		SDL_native_midi
		${CMAKE_DL_LIBS}
)

add_library(openc2e_core OBJECT
	src/openc2e/C2BrainMonitor.cpp
	src/openc2e/Agent.cpp
	src/openc2e/AgentHelpers.cpp
	src/openc2e/AgentRef.cpp
	src/openc2e/alloc_count.cpp
	src/openc2e/creatures/Biochemistry.cpp
	src/openc2e/Blackboard.cpp
	src/openc2e/Bubble.cpp
	src/openc2e/bytecode.cpp
	src/openc2e/creatures/c2eBrain.cpp
	src/openc2e/CallButton.cpp
	src/openc2e/Camera.cpp
	src/openc2e/caosException.cpp
	src/openc2e/caosparser.cpp
	src/openc2e/caosScript.cpp
	src/openc2e/caosValue.cpp
	src/openc2e/caos/caosVM_agent.cpp
	src/openc2e/caos/caosVM_camera.cpp
	src/openc2e/caos/caosVM_cdplayer.cpp
	src/openc2e/caos/caosVM_compound.cpp
	src/openc2e/caos/caosVM_core.cpp
	src/openc2e/caos/caosVM_creatures.cpp
	src/openc2e/caos/caosVM_debug.cpp
	src/openc2e/caos/caosVM_files.cpp
	src/openc2e/caos/caosVM_flow.cpp
	src/openc2e/caos/caosVM_genetics.cpp
	src/openc2e/caos/caosVM_history.cpp
	src/openc2e/caos/caosVM_input.cpp
	src/openc2e/caos/caosVM_map.cpp
	src/openc2e/caos/caosVM_motion.cpp
	src/openc2e/caos/caosVM_net.cpp
	src/openc2e/caosVM.cpp
	src/openc2e/caos/caosVM_ports.cpp
	src/openc2e/caos/caosVM_resources.cpp
	src/openc2e/caos/caosVM_scripts.cpp
	src/openc2e/caos/caosVM_sounds.cpp
	src/openc2e/caos/caosVM_time.cpp
	src/openc2e/caos/caosVM_variables.cpp
	src/openc2e/caos/caosVM_vectors.cpp
	src/openc2e/caos/caosVM_vehicles.cpp
	src/openc2e/caos/caosVM_world.cpp
	src/openc2e/Catalogue.cpp
	${GEN}/cmddata.cpp
	src/openc2e/CompoundAgent.cpp
	src/openc2e/AnimatablePart.cpp
	src/openc2e/ButtonPart.cpp
	src/openc2e/CameraPart.cpp
	src/openc2e/ChemicalNamesManager.cpp
	src/openc2e/CobManager.cpp
	src/openc2e/CompoundPart.cpp
	src/openc2e/DullPart.cpp
	src/openc2e/FixedTextPart.cpp
	src/openc2e/GraphPart.cpp
	src/openc2e/SpritePart.cpp
	src/openc2e/TextPart.cpp
	src/openc2e/TextEntryPart.cpp
	src/openc2e/creatures/CompoundCreature.cpp
	src/openc2e/creatures/Creature.cpp
	src/openc2e/creatures/CreatureAgent.cpp
	src/openc2e/creatures/CreatureAI.cpp
	src/openc2e/dialect.cpp
	src/openc2e/Engine.cpp
	src/openc2e/historyManager.cpp
	src/openc2e/imageManager.cpp
	src/openc2e/Lift.cpp
	src/openc2e/Map.cpp
	src/openc2e/MetaRoom.cpp
	src/openc2e/MusicManager.cpp
	src/openc2e/net/socket.cpp
	src/openc2e/NetBackend.cpp
	src/openc2e/creatures/oldBrain.cpp
	src/openc2e/parseException.cpp
	src/openc2e/partzorder.cpp
	src/openc2e/PathResolver.cpp
	src/openc2e/physics.cpp
	src/openc2e/PointerAgent.cpp
	src/openc2e/Port.cpp
	src/openc2e/prayManager.cpp
	src/openc2e/renderable.cpp
	src/openc2e/renderablezorder.cpp
	src/openc2e/Room.cpp
	src/openc2e/Scriptorium.cpp
	src/openc2e/SFCFile.cpp
	src/openc2e/SimpleAgent.cpp
	src/openc2e/creatures/SkeletalCreature.cpp
	src/openc2e/Sound.cpp
	src/openc2e/SoundManager.cpp
	src/openc2e/Vehicle.cpp
	src/openc2e/VoiceData.cpp
	src/openc2e/World.cpp
	src/openc2e/openc2eimgui/AgentInjector.cpp
	src/openc2e/openc2eimgui/BrainViewer.cpp
	src/openc2e/openc2eimgui/C1ToolBar.cpp
	src/openc2e/openc2eimgui/C2StatusBar.cpp
	src/openc2e/openc2eimgui/C2ToolBar.cpp
	src/openc2e/openc2eimgui/CreatureGrapher.cpp
	src/openc2e/openc2eimgui/Hatchery.cpp
	src/openc2e/openc2eimgui/ImGuiUtils.cpp
	src/openc2e/openc2eimgui/MainMenu.cpp
	src/openc2e/openc2eimgui/Openc2eImGui.cpp
)
target_include_directories(openc2e_core PRIVATE src/openc2e)
target_link_libraries(openc2e_core PUBLIC
	cxxopts
	imgui
	openc2e-common
	openc2e-fileformats
	openc2e-mngmusic
)
if (OPENC2E_USE_SERIALIZATION)
	target_sources(openc2e_core PRIVATE src/openc2e/caos/caosVM_ser_real.cpp)
	target_link_libraries(openc2e_core PUBLIC Boost::serialization)
else()
	target_sources(openc2e_core PRIVATE src/openc2e/caos/caosVM_ser_stub.cpp)
endif()

add_executable(openc2e-c2 src/openc2e/main.cpp)
target_include_directories(openc2e-c2 PRIVATE src/openc2e)
target_link_libraries(openc2e-c2 openc2e_core openc2e_sdlbackend)
if(WIN32)
	target_link_libraries(openc2e-c2 dbghelp ws2_32)
endif()

add_library(openc2e-session STATIC src/session/Session.cpp)
target_link_libraries(openc2e-session PUBLIC openc2e-common)
add_executable(openc2e src/session/main.cpp)
target_link_libraries(openc2e PRIVATE openc2e-session cxxopts SDL3::SDL3)
add_dependencies(openc2e opencreatures1 openc2e-c2)

add_executable(test_session src/session/SessionTest.cpp)
target_link_libraries(test_session openc2e-session gtest_main)

add_executable(test_openc2e
	src/openc2e/tests/CaosTest.cpp
	src/openc2e/tests/C2BrainMonitorTest.cpp
)
target_link_libraries(test_openc2e openc2e_core gtest_main)

add_library(opencreatures1_core STATIC
	src/opencreatures1/GameText.cpp
	src/opencreatures1/Biochemistry.cpp
	src/opencreatures1/C1MusicManager.cpp
	src/opencreatures1/CobInjector.cpp
	src/opencreatures1/CreatureBiochemistry.cpp
	src/opencreatures1/CreatureBrain.cpp
	src/opencreatures1/CreatureGenetics.cpp
	src/opencreatures1/CreatureSkeleton.cpp
	src/opencreatures1/BreedLibrary.cpp
	src/opencreatures1/CreatureSprites.cpp
	src/opencreatures1/DullPart.cpp
	src/opencreatures1/EngineContext.cpp
	src/opencreatures1/ImageManager.cpp
	src/opencreatures1/MacroCommands.cpp
	src/opencreatures1/MacroContext.cpp
	src/opencreatures1/MacroManager.cpp
	src/opencreatures1/C2Scripts.cpp
	src/opencreatures1/C2Brain.cpp
	src/opencreatures1/C2Cob.cpp
	src/opencreatures1/C2Chemistry.cpp
	src/opencreatures1/C2Creatures.cpp
	src/opencreatures1/C2Export.cpp
	src/opencreatures1/C2ExportFile.cpp
	src/opencreatures1/C2Genetics.cpp
	src/opencreatures1/C2Hatchery.cpp
	src/opencreatures1/C2History.cpp
	src/opencreatures1/C2Kits.cpp
	src/opencreatures1/C2Fixes.cpp
	src/opencreatures1/C2ScriptFixes.cpp
	src/opencreatures1/C2OrganNames.cpp
	src/opencreatures1/C2Population.cpp
	src/opencreatures1/C2Language.cpp
	src/opencreatures1/C2Music.cpp
	src/opencreatures1/C2Rooms.cpp
	src/opencreatures1/C2Strings.cpp
	src/opencreatures1/C2World.cpp
	src/opencreatures1/GameVersion.cpp
	src/opencreatures1/MapManager.cpp
	src/opencreatures1/MessageManager.cpp
	src/opencreatures1/PathManager.cpp
	src/opencreatures1/PointerManager.cpp
	src/opencreatures1/Recording.cpp
	src/opencreatures1/SFCSerialization.cpp
	src/opencreatures1/ViewportManager.cpp
	src/opencreatures1/WorldSystems.cpp
	src/opencreatures1/WorldCorrections.cpp
	src/opencreatures1/UIText.cpp
	src/opencreatures1/Wolfling.cpp
	src/opencreatures1/SaveAndShare.cpp
	src/opencreatures1/KitStock.cpp
	src/opencreatures1/KitPreferences.cpp
	src/opencreatures1/KitMonitoring.cpp
	src/opencreatures1/Graveyard.cpp
	src/opencreatures1/EggFiles.cpp
	src/opencreatures1/HdArt.cpp
	src/opencreatures1/Registration.cpp
	src/opencreatures1/objects/ObjectManager.cpp
	src/opencreatures1/C1ControlledSound.cpp
	src/opencreatures1/C1SoundManager.cpp
	src/opencreatures1/objects/Blackboard.cpp
	src/opencreatures1/objects/Bubble.cpp
	src/opencreatures1/objects/CallButton.cpp
	src/opencreatures1/objects/CompoundBubble.cpp
	src/opencreatures1/objects/CompoundObject.cpp
	src/opencreatures1/objects/Creature.cpp
	src/opencreatures1/objects/CreatureLanguage.cpp
	src/opencreatures1/objects/CreatureMind.cpp
	src/opencreatures1/objects/Lift.cpp
	src/opencreatures1/objects/Object.cpp
	src/opencreatures1/objects/ObjectNames.cpp
	src/opencreatures1/objects/PointerTool.cpp
	src/opencreatures1/objects/Scenery.cpp
	src/opencreatures1/objects/SimpleObject.cpp
	src/opencreatures1/objects/Vehicle.cpp
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
	target_compile_options(opencreatures1_core BEFORE PRIVATE -Wconversion -Wsign-conversion -Wsign-compare)
endif()
target_include_directories(opencreatures1_core PUBLIC src/opencreatures1)
target_link_libraries(opencreatures1_core PUBLIC
	openc2e-common
	openc2e-fileformats
	openc2e-mngmusic
	imgui
	ZLIB::ZLIB
)

add_executable(opencreatures1
	src/opencreatures1/CrashReport.cpp
	src/opencreatures1/Family.cpp
	src/opencreatures1/FileDialogs.cpp
	src/opencreatures1/GameUI.cpp
	src/opencreatures1/KitWindows.cpp
	src/opencreatures1/Kits.cpp
	src/opencreatures1/PhotoAlbum.cpp
	src/opencreatures1/UIArt.cpp
	src/opencreatures1/UIImages.cpp
	src/opencreatures1/UIStyle.cpp
	src/opencreatures1/DayNight.cpp
	src/opencreatures1/RecordingUI.cpp
	src/opencreatures1/main.cpp
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
	target_compile_options(opencreatures1 BEFORE PRIVATE -Wconversion -Wsign-conversion -Wsign-compare)
endif()
# optional local additions, built in when present
file(GLOB OPENC1_LOCAL_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/opencreatures1/local/*.cpp")
if(OPENC1_LOCAL_SOURCES)
	target_sources(opencreatures1 PRIVATE ${OPENC1_LOCAL_SOURCES})
	target_compile_definitions(opencreatures1 PRIVATE OPENC1_LOCAL_FEATURES=1)
endif()
target_link_libraries(opencreatures1 opencreatures1_core openc2e_sdlbackend)
# crash reports name the build: the source revision, build type and processor
execute_process(COMMAND git rev-parse --short HEAD WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
	OUTPUT_VARIABLE OPENC1_REVISION OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
target_compile_definitions(opencreatures1 PRIVATE OPENC1_BUILD_ID="${OPENC1_REVISION} ${CMAKE_BUILD_TYPE} ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR}")
if(WIN32)
	# the crash backtrace printer (MinGW doesn't honour #pragma comment(lib)); OLE and the
	# shell for dragging exported creatures out of the window
	target_link_libraries(opencreatures1 dbghelp ole32 shell32 uuid psapi)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
	# iPad and iPhone: an app bundle; the player copies the game's folder into its Documents
	# (build-scripts/build-ios.sh)
	set(OPENC1_IOS_BUNDLE_ID "com.jeffdehut.opencreatures1" CACHE STRING "iOS bundle identifier")
	set(OPENC1_IOS_TEAM "" CACHE STRING "Apple developer team ID for signing")
	set(OPENC1_IOS_VERSION "1.0" CACHE STRING "iOS marketing version")
	set(OPENC1_IOS_BUILD "1" CACHE STRING "iOS build number (raise for every TestFlight upload)")
	set_target_properties(opencreatures1 PROPERTIES
		MACOSX_BUNDLE TRUE
		MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/ios/Info.plist.in
		MACOSX_BUNDLE_GUI_IDENTIFIER ${OPENC1_IOS_BUNDLE_ID}
		MACOSX_BUNDLE_BUNDLE_NAME "Creatures"
		MACOSX_BUNDLE_SHORT_VERSION_STRING ${OPENC1_IOS_VERSION}
		MACOSX_BUNDLE_BUNDLE_VERSION ${OPENC1_IOS_BUILD}
		XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER ${OPENC1_IOS_BUNDLE_ID}
		XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${OPENC1_IOS_TEAM}"
		XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
		XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
		XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "15.0"
		XCODE_ATTRIBUTE_ASSETCATALOG_COMPILER_APPICON_NAME AppIcon
	)
	target_sources(opencreatures1 PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ios/Assets.xcassets)
	set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/ios/Assets.xcassets PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
elseif(APPLE)
	# dragging exported creatures out of the window
	target_sources(opencreatures1 PRIVATE src/opencreatures1/DragOutMac.m)
	target_link_libraries(opencreatures1 "-framework Cocoa")
	add_executable(test_c1_drag_out src/opencreatures1/tests/DragOutMacTest.m)
	target_link_libraries(test_c1_drag_out "-framework Cocoa")
	foreach(scenario drag_end_is_not_success successful_write cancel missing_directory existing_destination missing_source abandoned_promise menu_tracking)
		add_test(NAME c1_finder.${scenario} COMMAND test_c1_drag_out ${scenario})
	endforeach()
endif()
if(MINGW)
	# a game, not a console program: no console window
	target_link_options(opencreatures1 PRIVATE -mwindows)
	target_link_options(openc2e-c2 PRIVATE -mwindows)
	target_link_options(openc2e PRIVATE -mwindows)
endif()

add_executable(c1recording-convert src/opencreatures1/RecordingConvert.cpp)
target_link_libraries(c1recording-convert opencreatures1_core)

add_executable(test_opencreatures1
	src/opencreatures1/tests/BiochemistryTest.cpp
	src/opencreatures1/tests/ReproductionTest.cpp
	src/opencreatures1/tests/RecordingTest.cpp
	src/opencreatures1/tests/ExportTest.cpp
	src/opencreatures1/tests/C2ExportTest.cpp
	src/opencreatures1/tests/MacroTest.cpp
	src/opencreatures1/tests/PickupTest.cpp
	src/opencreatures1/tests/LiftTest.cpp
	src/opencreatures1/tests/WolflingTest.cpp
	src/opencreatures1/tests/SleepTest.cpp
	src/opencreatures1/tests/ScriptoriumTest.cpp
	src/opencreatures1/tests/StimulusTest.cpp
	src/opencreatures1/tests/FeedingTest.cpp
	src/opencreatures1/tests/BrainTest.cpp
	src/opencreatures1/tests/KitStockTest.cpp
	src/opencreatures1/tests/C2BrainTest.cpp
	src/opencreatures1/tests/C2CobTest.cpp
	src/opencreatures1/tests/C2ChemistryTest.cpp
	src/opencreatures1/tests/C2GeneticsTest.cpp
	src/opencreatures1/tests/C2RoomsTest.cpp
	src/opencreatures1/tests/C2ScriptSkipTest.cpp
	src/opencreatures1/tests/C2ScriptFixesTest.cpp
	src/opencreatures1/tests/EngineWorldBatchTest.cpp
	src/opencreatures1/tests/AnimationTest.cpp
	src/opencreatures1/tests/ExpressionTest.cpp
	src/opencreatures1/tests/GameTextTest.cpp
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" OR CMAKE_CXX_COMPILER_ID MATCHES "GNU")
	target_compile_options(test_opencreatures1 BEFORE PRIVATE -Wconversion -Wsign-conversion -Wsign-compare)
endif()
target_link_libraries(test_opencreatures1 opencreatures1_core gtest_main)

add_executable(attparser src/tools/attparser.cpp)
target_link_libraries(attparser openc2e-fileformats)

add_executable(caos_to_bytecode src/tools/caos_to_bytecode.cpp)
target_link_libraries(caos_to_bytecode openc2e_core)

add_executable(change_breed_slot src/tools/change_breed_slot.cpp)
target_link_libraries(change_breed_slot openc2e-fileformats)

add_executable(cobdumper src/tools/cobdumper.cpp)
target_link_libraries(cobdumper openc2e_core)

add_executable(creaturesarchivedumper src/tools/creaturesarchivedumper.cpp)
target_link_libraries(creaturesarchivedumper openc2e-common z)

add_executable(expdumper src/tools/expdumper.cpp)
target_link_libraries(expdumper openc2e-fileformats)

add_executable(mngdumper src/tools/mngdumper.cpp)
target_link_libraries(mngdumper openc2e-fileformats)

add_executable(mngbuild src/tools/mngbuild.cpp)
target_link_libraries(mngbuild openc2e-fileformats)

add_executable(mngplayer
	src/tools/mngplayer.cpp
)
target_link_libraries(mngplayer openc2e_sdlbackend openc2e-mngmusic openc2e-fileformats)

add_executable(mngplayer2
    src/mngplayer2/mngplayer2.cpp
    src/mngplayer2/mngplayer2.rc
)
target_link_libraries(mngplayer2
	nativefiledialog
	openc2e-mngmusic
	openc2e_sdlbackend
)
if(WIN32)
	set_target_properties(mngplayer2 PROPERTIES WIN32_EXECUTABLE TRUE OUTPUT_NAME MNGPlayer2)
endif()

add_executable(pefiledumper src/tools/pefiledumper.cpp)
target_link_libraries(pefiledumper openc2e-fileformats)

add_executable(praydumper src/tools/praydumper.cpp)
target_link_libraries(praydumper openc2e-fileformats)

add_executable(praybuilder src/tools/praybuilder.cpp)
target_link_libraries(praybuilder openc2e-fileformats)

add_executable(sfcdumper src/tools/sfcdumper.cpp)
target_link_libraries(sfcdumper openc2e-fileformats)

add_executable(spritedumper src/tools/spritedumper.cpp)
target_link_libraries(spritedumper openc2e-fileformats)

add_executable(translate_voice
	src/tools/translate_voice.cpp
)
target_link_libraries(translate_voice openc2e-common openc2e_core openc2e_sdlbackend)

# tests
enable_testing()
include(GoogleTest)
include(Openc2eOutputOnTestFailure)

gtest_discover_tests(test_session DISCOVERY_TIMEOUT 30)
gtest_discover_tests(test_openc2e DISCOVERY_TIMEOUT 30)
gtest_discover_tests(test_opencreatures1 DISCOVERY_TIMEOUT 30)
gtest_discover_tests(test_common DISCOVERY_TIMEOUT 30)
gtest_discover_tests(test_fileformats DISCOVERY_TIMEOUT 30)

# Generated files
get_target_property(CAOSVM_FILES openc2e_core SOURCES)
list(FILTER CAOSVM_FILES INCLUDE REGEX "^src/openc2e/caos/caosVM_.*\.cpp$")
add_custom_command(
	OUTPUT ${GEN}/commandinfo.json
	COMMAND ${CMAKE_COMMAND} -E make_directory "${GEN}"
	COMMAND ${Python_EXECUTABLE} scripts/parsedocs.py ${CAOSVM_FILES} > ${GEN}/commandinfo.json
	DEPENDS scripts/parsedocs.py ${CAOSVM_FILES}
	WORKING_DIRECTORY ${SRC})

add_custom_command(
	OUTPUT ${BIN}/caosdocs.html
	COMMAND ${Python_EXECUTABLE} scripts/writehtml.py ${GEN}/commandinfo.json > ${BIN}/caosdocs.html
	DEPENDS scripts/writehtml.py scripts/docs.css ${GEN}/commandinfo.json
	WORKING_DIRECTORY ${SRC})

add_custom_command(
	OUTPUT ${GEN}/cmddata.cpp
	COMMAND ${CMAKE_COMMAND} -E make_directory "${GEN}"
	COMMAND ${Python_EXECUTABLE} scripts/writecmds.py ${GEN}/commandinfo.json > ${GEN}/cmddata.cpp
	DEPENDS scripts/writecmds.py ${GEN}/commandinfo.json
	WORKING_DIRECTORY ${SRC})

# Not for iOS: the app doesn't need the CAOS docs, and Xcode won't attach commandinfo.json's
# command to both openc2e_core and docs
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
	add_custom_target(docs ALL DEPENDS ${BIN}/caosdocs.html)
endif()

install(FILES
	AUTHORS
	COPYING
	README.md
	${BIN}/caosdocs.html
	${GEN}/commandinfo.json
	DESTINATION "."
)
install(TARGETS
	openc2e
	openc2e-c2
	opencreatures1
	cobdumper
	mngdumper
	praybuilder
	praydumper
	spritedumper
	DESTINATION "."
)

install(TARGETS
	mngplayer2
	DESTINATION "."
	COMPONENT mngplayer2
)

if(WIN32)
	set(CPACK_GENERATOR ZIP)
else()
	set(CPACK_GENERATOR TGZ)
endif()
include(Openc2eReadGitRev)
set(CPACK_PACKAGE_VERSION "${git_short_rev}")
include(CPack)

# Source-component notices accompany installed binaries as well as app bundles.
install(FILES third_party/librecreatures/LICENSE third_party/librecreatures/NOTICE.md
	DESTINATION share/doc/openc2e/librecreatures)
