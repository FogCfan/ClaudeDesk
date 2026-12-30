cmake_minimum_required(VERSION 3.24)
project(ClaudeDesk VERSION 0.1 LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJCXX)  # lecteur vidéo (src/ui/VideoPlayer_mac.mm)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(CLAUDEDESK_BUILD_TESTS "Construire les tests unitaires" ON)

include(FetchContent)

# --- Dépendances --------------------------------------------------------------
find_package(SDL3 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Freetype REQUIRED)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)  # archives .zip de l'export de projets (util/Zip)

FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.92.9b-docking
    GIT_SHALLOW    TRUE)
FetchContent_MakeAvailable(imgui)

add_library(imgui_lib STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp
    ${imgui_SOURCE_DIR}/misc/freetype/imgui_freetype.cpp)
# Polices rendues par FreeType (plus nettes, emoji en couleur) ; stb_truetype reste disponible.
target_compile_definitions(imgui_lib PUBLIC IMGUI_ENABLE_FREETYPE IMGUI_ENABLE_STB_TRUETYPE
    IMGUI_USE_WCHAR32)  # sans lui, tout caractère au-delà de U+FFFF (emoji) s'affiche « � »
# Essais de vrais clics (src/app/ClickProbe) : points d'accroche de test d'ImGui, en Debug seulement.
target_compile_definitions(imgui_lib PUBLIC $<$<CONFIG:Debug>:IMGUI_ENABLE_TEST_ENGINE>)
target_include_directories(imgui_lib PUBLIC
    ${imgui_SOURCE_DIR}/misc/freetype
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${imgui_SOURCE_DIR}/misc/cpp)
target_link_libraries(imgui_lib PUBLIC SDL3::SDL3 Freetype::Freetype)

function(desk_warnings tgt)
    target_compile_options(${tgt} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
endfunction()

# Copie les DLL du runtime MinGW à côté de l'exécutable (lancement hors MSYS2).
function(desk_copy_runtime tgt)
    if(NOT WIN32)
        return()
    endif()
    get_filename_component(_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    foreach(dll libstdc++-6.dll libgcc_s_seh-1.dll libwinpthread-1.dll)
        if(EXISTS "${_bin}/${dll}")
            add_custom_command(TARGET ${tgt} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_bin}/${dll}" $<TARGET_FILE_DIR:${tgt}>)
        endif()
    endforeach()
endfunction()

# --- Coeur (sans SDL ni ImGui : testable) -------------------------------------
add_library(desk_core STATIC
    src/util/Shortcuts.cpp
    src/util/Strings.cpp
    src/util/Paths.cpp
    src/claude/CommandLine.cpp
    src/claude/SessionConfig.cpp
    src/claude/Transcript.cpp
    src/claude/Artifacts.cpp
    src/claude/ClaudeSession.cpp
    src/claude/Auth.cpp
    src/claude/ChildEnv.cpp
    src/claude/ApiBudget.cpp
    src/claude/Models.cpp
    src/claude/CliUpdate.cpp
    src/claude/OneShot.cpp
    src/claude/UsageTracker.cpp
    src/claude/History.cpp
    src/claude/Orchestrator.cpp
    src/claude/AccessRequests.cpp
    src/claude/Friction.cpp
    src/claude/TaskHistory.cpp
    src/claude/OrchArbiter.cpp
    src/claude/OrchRuns.cpp
    src/claude/SuperAgents.cpp
    src/claude/Designer.cpp
    src/claude/ProjectKind.cpp
    src/claude/LocalModes.cpp
    src/claude/LocalHttp.cpp
    src/claude/LocalScheduler.cpp
    src/claude/Verifier.cpp
    src/claude/ChangeReview.cpp
    src/claude/Worktrees.cpp
    src/claude/LocalWorker.cpp
    src/claude/Reviewer.cpp
    src/claude/LocalTask.cpp
    src/claude/RoutingStats.cpp
    src/claude/LocalLane.cpp
    src/claude/QuotaPacer.cpp
    src/claude/LocalRuntime.cpp
    src/providers/Catalog.cpp
    src/providers/Accounts.cpp
    src/providers/Ledger.cpp
    src/providers/Translate.cpp
    src/providers/Gateway.cpp
    src/providers/Router.cpp
    src/providers/Hub.cpp
    src/workspace/Workspace.cpp
    src/workspace/ProjectTransfer.cpp
    src/workspace/ProjectResume.cpp
    src/util/Zip.cpp
    src/util/DocText.cpp
    src/app/Settings.cpp
    src/app/DashModel.cpp
    src/app/DashSaved.cpp
    src/app/OrchResults.cpp
    src/app/OrchSettingsModel.cpp
    src/app/PaletteModel.cpp
    src/app/Schedule.cpp
    src/app/VersionSwitch.cpp)
# Processus enfant : Win32 ou POSIX (macOS, Linux).
if(WIN32)
    target_sources(desk_core PRIVATE src/claude/Process.cpp)
    target_link_libraries(desk_core PUBLIC crypt32)  # DPAPI : clé API chiffrée (ChildEnv.cpp)
    target_link_libraries(desk_core PUBLIC ws2_32)   # sockets : serveur local des modes d'économie (LocalHttp.cpp)
    # Passerelle des comptes d'IA : client HTTPS vers les fournisseurs (WinHTTP, fourni par Windows)
    target_sources(desk_core PRIVATE src/providers/Upstream_win.cpp)
    target_link_libraries(desk_core PUBLIC winhttp)
else()
    target_sources(desk_core PRIVATE src/claude/Process_posix.cpp)
    # Passerelle des comptes d'IA : client HTTPS vers les fournisseurs (libcurl, fourni par macOS)
    find_package(CURL REQUIRED)
    target_sources(desk_core PRIVATE src/providers/Upstream_curl.cpp)
    target_link_libraries(desk_core PUBLIC CURL::libcurl)
endif()
target_include_directories(desk_core PUBLIC src)
target_link_libraries(desk_core PUBLIC nlohmann_json::nlohmann_json Threads::Threads ZLIB::ZLIB)
desk_warnings(desk_core)

# --- Application ---------------------------------------------------------------
add_executable(ClaudeDesk
    src/main.cpp
    src/app/App.cpp
    src/app/AppMenus.cpp
    src/app/Tray.cpp
    src/ui/Theme.cpp
    src/ui/Markdown.cpp
    src/ui/ConversationView.cpp
    src/ui/PromptEditor.cpp
    src/ui/ClipboardImage.cpp
    src/ui/ArtifactsView.cpp
    src/ui/Dictation.cpp
    src/ui/Preview.cpp
    src/ui/ShellThumb.cpp
    src/ui/VideoPlayer.cpp
    src/ui/StbImage.cpp
    src/ui/UsagePanel.cpp
    src/ui/TransferPanel.cpp
    src/ui/ResumePanel.cpp
    src/ui/ConfigPanel.cpp
    src/ui/CliUpdatePanel.cpp
    src/ui/WorkspacePanel.cpp
    src/ui/PermissionPanel.cpp
    src/ui/Dashboard.cpp
    src/ui/FeedPage.cpp
    src/ui/StepPage.cpp
    src/ui/StepFlows.cpp
    src/ui/CommandPalette.cpp
    src/ui/DelegateForm.cpp
    src/ui/RequestBar.cpp
    src/ui/Attention.cpp
    src/ui/OrchControl.cpp
    src/ui/PublishCard.cpp
    src/ui/AccessCard.cpp
    src/app/Scenario.cpp
    src/app/ClickProbe.cpp
    src/ui/OverflowProbe.cpp
    src/ui/OrchestratorPanel.cpp
    src/ui/LocalModesPanel.cpp
    src/ui/DesignerPanel.cpp
    src/ui/AccountsPanel.cpp
    src/ui/Tutorial.cpp
    src/ui/LoginPanel.cpp
    src/ui/BillingPanel.cpp
    src/ui/StopAgents.cpp
    src/ui/ConversationActions.cpp
    src/ui/ReviewPanel.cpp
    src/ui/SchedulePanel.cpp
    src/ui/Icons.cpp
    src/ui/Anim.cpp)
target_link_libraries(ClaudeDesk PRIVATE desk_core imgui_lib SDL3::SDL3)
if(APPLE)
    target_link_libraries(ClaudeDesk PRIVATE objc)  # dictée du système (Dictation.cpp)
    target_sources(ClaudeDesk PRIVATE src/ui/VideoPlayer_mac.mm)
    set_source_files_properties(src/ui/VideoPlayer_mac.mm PROPERTIES
        COMPILE_OPTIONS "-std=c++20;-fobjc-arc;-Wno-deprecated-declarations")
    target_link_libraries(ClaudeDesk PRIVATE "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
        "-framework QuartzCore" "-framework Foundation" "-framework CoreGraphics")
endif()
if(WIN32)
    target_link_libraries(ClaudeDesk PRIVATE ole32 oleaut32 uuid shell32 gdi32)  # vignettes (ShellThumb.cpp), vidéo (VideoPlayer.cpp)
    # Icône de l'application (exe, raccourcis, barre des tâches) : assets/icon/make_icon.py la régénère.
    target_sources(ClaudeDesk PRIVATE assets/icon/claudedesk.rc)
    # windres ne déclare pas l'.ico qu'il inclut : sans ceci, une icône régénérée n'est pas reprise.
    set_source_files_properties(assets/icon/claudedesk.rc PROPERTIES
        OBJECT_DEPENDS ${CMAKE_SOURCE_DIR}/assets/icon/claudedesk.ico)
endif()
if(WIN32 AND CMAKE_BUILD_TYPE STREQUAL "Release")
    set_target_properties(ClaudeDesk PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
desk_warnings(ClaudeDesk)
# Polices fournies (Inter, JetBrains Mono ; licence SIL OFL) : dossier fonts/ à côté de l'exécutable.
add_custom_command(TARGET ClaudeDesk POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets/fonts $<TARGET_FILE_DIR:ClaudeDesk>/fonts)
if(WIN32)
    # Toutes les DLL nécessaires (SDL3, FreeType + dépendances, runtime) à côté de l'exe :
    # l'application se lance ensuite hors de MSYS2 (double-clic).
    get_filename_component(_msys_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    add_custom_command(TARGET ClaudeDesk POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:ClaudeDesk> -DSEARCH_DIR=${_msys_bin}
                -P ${CMAKE_SOURCE_DIR}/cmake/CopyRuntimeDeps.cmake)
endif()

# --- Tests ---------------------------------------------------------------------
if(CLAUDEDESK_BUILD_TESTS)
    FetchContent_Declare(doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG        v2.5.3
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  _header_only)
    FetchContent_MakeAvailable(doctest)

    enable_testing()
    add_executable(desk_tests
        tests/test_main.cpp
        tests/test_strings.cpp
        tests/test_dashboard.cpp
        tests/test_step.cpp
        tests/test_dash_saved.cpp
        tests/test_orch_results.cpp
        tests/test_orch_settings.cpp
        tests/test_palette.cpp
        tests/test_fit_text.cpp
        tests/test_shortcuts.cpp
        tests/test_overflow.cpp
        tests/test_protocol.cpp
        tests/test_change_review.cpp
        tests/test_schedule.cpp
        tests/test_models.cpp
        tests/test_cli_update.cpp
        tests/test_workspace.cpp
        tests/test_transfer.cpp
        tests/test_resume.cpp
        tests/test_orchestrator.cpp
        tests/test_friction.cpp
        tests/test_orch_arbiter.cpp
        tests/test_orch_runs.cpp
        tests/test_designer.cpp
        tests/test_auth.cpp
        tests/test_billing.cpp
        tests/test_energy.cpp
        tests/test_project_kind.cpp
        tests/test_local_modes.cpp
        tests/test_local_http.cpp
        tests/test_local_scheduler.cpp
        tests/test_verifier.cpp
        tests/test_worktrees.cpp
        tests/test_local_worker.cpp
        tests/test_reviewer.cpp
        tests/test_local_task.cpp
        tests/test_routing_stats.cpp
        tests/test_local_lane.cpp
        tests/test_lane_bench.cpp
        tests/test_pacer.cpp
        tests/test_usage.cpp
        tests/test_artifacts.cpp
        tests/test_task_history.cpp
        tests/test_providers.cpp
        tests/test_gateway_e2e.cpp
        tests/test_oneshot_fallback.cpp
        tests/test_theme.cpp
        tests/test_glyphs.cpp
        tests/test_version_switch.cpp)
    # test_glyphs lit les textes de src/ et les polices fournies.
    target_compile_definitions(desk_tests PRIVATE CLAUDEDESK_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    target_link_libraries(desk_tests PRIVATE Freetype::Freetype)
    target_include_directories(desk_tests PRIVATE ${doctest_SOURCE_DIR})
    target_link_libraries(desk_tests PRIVATE desk_core)
    desk_warnings(desk_tests)
    desk_copy_runtime(desk_tests)
    add_test(NAME desk_tests COMMAND desk_tests)
endif()
