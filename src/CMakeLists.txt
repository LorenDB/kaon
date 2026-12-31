set(CMAKE_AUTOMOC ON)

if(KAON_OPENXR)
    find_package(OpenXR REQUIRED)
endif()

set(KAON_HEADSET_SOURCES)
if(KAON_OPENXR)
    list(APPEND KAON_HEADSET_SOURCES
        OpenXrSession.cpp
        OpenXrSession.h
        WivrnLauncher.cpp
        WivrnLauncher.h)
endif()

qt_add_executable(kaon
    main.cpp
)

# Theme and Nav are QML singletons
set_source_files_properties(qml/Theme.qml qml/Nav.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(kaon
    URI dev.lorendb.kaon
    VERSION 1.0

    QML_FILES
        qml/Dialogs.qml
        qml/GamepadNav.qml
        qml/Main.qml
        qml/Nav.qml
        qml/Theme.qml

        qml/components/AutoNumberField.qml
        qml/components/BackBar.qml
        qml/components/DownloadQueue.qml
        qml/components/Chip.qml
        qml/components/EyeOrder.qml
        qml/components/GlassDialog.qml
        qml/components/GlassMenu.qml
        qml/components/GlassScrollBar.qml
        qml/components/GlassSurface.qml
        qml/components/Icon.qml
        qml/components/KeyCombo.qml
        qml/components/LaunchOptions.qml
        qml/components/Led.qml
        qml/components/NotchButton.qml
        qml/components/PageLayer.qml
        qml/components/RoundedImage.qml
        qml/components/Segmented.qml
        qml/components/TextBox.qml
        qml/components/ToggleSwitch.qml
        qml/components/VButton.qml
        qml/components/VisorFrame.qml
        qml/components/VText.qml

        qml/game/GameView.qml
        qml/game/LensView.qml
        qml/game/ModConfigView.qml
        qml/game/ToolsPanel.qml
        qml/game/VersionMenu.qml

        qml/library/FilterPopup.qml
        qml/library/GameCard.qml
        qml/library/LibraryView.qml

        qml/mods/ModsView.qml

        qml/settings/AddGameView.qml
        qml/settings/SettingsView.qml

    SOURCES
        Aptabase.cpp
        Aptabase.h
        Archive.cpp
        Archive.h
        Background.h
        DownloadManager.cpp
        DownloadManager.h
        Game.cpp
        Game.h
        Gamepad.cpp
        Gamepad.h
        GameExecutablePickerModel.cpp
        GameExecutablePickerModel.h
        GamesFilterModel.cpp
        GamesFilterModel.h
        GameStatus.cpp
        GameStatus.h
        GitHub.cpp
        GitHub.h
        Launcher.cpp
        Launcher.h
        LaunchOptions.cpp
        LaunchOptions.h
        UpdateChecker.cpp
        UpdateChecker.h
        VDF.cpp
        VDF.h
        VrEnvironment.cpp
        VrEnvironment.h
        VrOverlay.cpp
        VrOverlay.h
        ${KAON_HEADSET_SOURCES}
        Wine.cpp
        Wine.h
        WinePrefix.cpp
        WinePrefix.h
        Flatpak.cpp
        Flatpak.h

        mods/AvowedUEVR.cpp
        mods/AvowedUEVR.h
        mods/BepInExConfigManager.cpp
        mods/BepInExConfigManager.h
        mods/ConfigText.cpp
        mods/ConfigText.h
        mods/ModConfig.cpp
        mods/ModConfig.h
        mods/Bepinex.cpp
        mods/Bepinex.h
        mods/CustomUEVR.cpp
        mods/CustomUEVR.h
        mods/CyberpunkVR.cpp
        mods/CyberpunkVR.h
        mods/Dotnet.cpp
        mods/Dotnet.h
        mods/GitHubMod.cpp
        mods/GitHubMod.h
        mods/L4D2VR.cpp
        mods/L4D2VR.h
        mods/Lana2VR.cpp
        mods/Lana2VR.h
        mods/LanaScreenMod.cpp
        mods/LanaScreenMod.h
        mods/LanaVR.cpp
        mods/LanaVR.h
        mods/Mod.cpp
        mods/Mod.h
        mods/ModsFilterModel.cpp
        mods/ModsFilterModel.h
        mods/OpenXrCas.cpp
        mods/OpenXrCas.h
        mods/OptiScaler.cpp
        mods/OptiScaler.h
        mods/Portal1VR.cpp
        mods/Portal1VR.h
        mods/Portal1VRInstall.cpp
        mods/Portal1VRInstall.h
        mods/Portal2VR.cpp
        mods/Portal2VR.h
        mods/UEVR.cpp
        mods/UEVR.h
        mods/UEVRAFW.cpp
        mods/UEVRAFW.h
        mods/UEVRJoeyhodge.cpp
        mods/UEVRJoeyhodge.h
        mods/UevrPlugins.cpp
        mods/UevrPlugins.h
        mods/UevrProfileCatalog.cpp
        mods/UevrProfileCatalog.h
        mods/UevrProfiles.cpp
        mods/UevrProfiles.h
        mods/Uni2VR.cpp
        mods/Uni2VR.h
        mods/UnrealVrPlugins.cpp
        mods/UnrealVrPlugins.h
        mods/UUVR.cpp
        mods/UUVR.h
        mods/VrPerfKit.cpp
        mods/VrPerfKit.h

        stores/CustomGames.cpp
        stores/CustomGames.h
        stores/Epic.cpp
        stores/Epic.h
        stores/Heroic.cpp
        stores/Heroic.h
        stores/Itch.cpp
        stores/Itch.h
        stores/LibraryCache.cpp
        stores/LibraryCache.h
        stores/Steam.cpp
        stores/Steam.h
        stores/Store.cpp
        stores/Store.h

    RESOURCES
        qml/fonts/Nunito-Bold.ttf
        qml/fonts/Nunito-ExtraBold.ttf
        qml/fonts/Nunito-Medium.ttf
        qml/fonts/Nunito-Regular.ttf
        qml/fonts/OFL.txt
        qml/icons/kaon.svg
)

# needed to make the QML module compilation find headers that aren't directly in src
target_include_directories(kaon PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/mods>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/stores>
)
if(KAON_OPENXR)
    target_include_directories(kaon PUBLIC ${OpenXR_INCLUDE_DIR})
    target_compile_definitions(kaon PRIVATE KAON_OPENXR)
endif()
if(KAON_OPENVR)
    target_compile_definitions(kaon PRIVATE KAON_OPENVR)
endif()
target_precompile_headers(kaon PUBLIC pch.h)

target_link_libraries(kaon
    PRIVATE
        Qt6::Concurrent
        Qt6::Core
        Qt6::Quick
        Qt6::QuickControls2
        Qt6::Widgets
        Qt6::Sql
        ValveFileVDF
        ${CMAKE_DL_LIBS}
)
if(KAON_OPENVR)
    target_link_libraries(kaon PRIVATE openvr_api)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(kaon PRIVATE -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

include(GNUInstallDirs)
install(TARGETS kaon
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
