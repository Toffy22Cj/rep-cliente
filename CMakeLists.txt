cmake_minimum_required(VERSION 3.16)

project(Rep VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS Quick QuickControls2 Network)
option(REP_BUILD_TESTS "Compilar las pruebas automáticas (QtTest/CTest)" ON)
if(ANDROID)
    set(REP_BUILD_LAUNCHER_DEF OFF)
else()
    set(REP_BUILD_LAUNCHER_DEF ON)
endif()
option(REP_BUILD_LAUNCHER "Compilar el gestor de ciclo de vida independiente rep-launcher" ${REP_BUILD_LAUNCHER_DEF})
option(REP_BUILD_LAUNCHER_GUI "Compilar el centro de control gráfico rep-launcher-gui" ${REP_BUILD_LAUNCHER_DEF})
option(REP_BUILD_UPDATER "Compilar el sistema de actualizaciones independiente rep-updater" ${REP_BUILD_LAUNCHER_DEF})
# QtKeychain: almacenamiento seguro del token en el llavero del sistema (escritorio).
# Si está instalado fuera de las rutas estándar, use -DCMAKE_PREFIX_PATH=<ruta>.
# En Android el token va al almacenamiento privado de la app (aislado por el sistema).
if(ANDROID)
    set(REP_USAR_KEYCHAIN_DEF OFF)
else()
    set(REP_USAR_KEYCHAIN_DEF ON)
endif()
option(REP_USAR_KEYCHAIN "Guardar el token con QtKeychain" ${REP_USAR_KEYCHAIN_DEF})
if(REP_USAR_KEYCHAIN)
    find_package(Qt6Keychain REQUIRED)
endif()

qt_standard_project_setup(REQUIRES 6.8)

set(HEADERS
    api/ApiConfig.h
    api/HttpClient.h
    api/ApiCliente.h
    api/AuthService.h
    api/EstudianteService.h
    api/ProfesorService.h
    api/AdminService.h
    core/SessionManager.h
    core/AlmacenLocal.h
    core/Sincronizacion.h
    core/Descubrimiento.h
    core/security/ICredentialStore.h
    core/security/SecureTokenStorage.h
    core/security/ArchivoPrivadoCredentialStore.h
    models/Enums.h
    models/Usuario.h
    models/Profesor.h
    models/Estudiante.h
    models/AuthDTOs.h
    models/AdminDTOs.h
    models/StudentDTOs.h
    models/ProfesorDTOs.h
    models/MateriaModel.h
    models/ActividadModel.h
    models/PreguntaModel.h
    models/CursoModel.h
    viewmodels/LoginViewModel.h
    viewmodels/EstudianteViewModel.h
    viewmodels/ProfesorViewModel.h
    viewmodels/ReportsViewModel.h
    viewmodels/AdminViewModel.h
)

set(SOURCES
    api/HttpClient.cpp
    api/ApiCliente.cpp
    api/AuthService.cpp
    api/EstudianteService.cpp
    api/ProfesorService.cpp
    api/AdminService.cpp
    core/AlmacenLocal.cpp
    core/Sincronizacion.cpp
    core/Descubrimiento.cpp
    core/security/SecureTokenStorage.cpp
    core/security/ArchivoPrivadoCredentialStore.cpp
    models/PreguntaModel.cpp
    viewmodels/LoginViewModel.cpp
    viewmodels/EstudianteViewModel.cpp
    viewmodels/ProfesorViewModel.cpp
    viewmodels/ReportsViewModel.cpp
    viewmodels/AdminViewModel.cpp
)

# Lógica de la aplicación (red, sesión, modelos, ViewModels) en una biblioteca que
# enlazan tanto la aplicación como las pruebas automáticas.
if(REP_USAR_KEYCHAIN)
    list(APPEND HEADERS core/security/QtKeychainCredentialStore.h)
    list(APPEND SOURCES core/security/QtKeychainCredentialStore.cpp)
endif()
qt_add_library(repcore STATIC ${HEADERS} ${SOURCES})
target_include_directories(repcore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(repcore PUBLIC Qt6::Quick Qt6::Network)
if(REP_USAR_KEYCHAIN)
    target_link_libraries(repcore PUBLIC qt6keychain)
    target_compile_definitions(repcore PUBLIC REP_USAR_KEYCHAIN)
endif()

qt_add_executable(appRep main.cpp)

target_compile_definitions(appRep PRIVATE PROJECT_VERSION_STRING="${PROJECT_VERSION}")

# Tokens de diseño accesibles con "import Rep" como singleton Theme
set_source_files_properties(qml/theme/Theme.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

set(QML_FILES
    qml/Main.qml
    qml/AdminWindow.qml
    qml/theme/Theme.qml
    qml/components/Adjunto.qml
    qml/components/ApiRequests.qml
    qml/components/AppButton.qml
    qml/components/AppTabButton.qml
    qml/components/AppTextField.qml
    qml/components/Avatar.qml
    qml/components/Badge.qml
    qml/components/BannerConexion.qml
    qml/components/BotonActualizar.qml
    qml/components/Toast.qml
    qml/components/SelectorPeriodo.qml
    qml/components/ResultadoActividad.qml
    qml/components/SelectorServidor.qml
    qml/components/VistaHorario.qml
    qml/components/Card.qml
    qml/components/DatePicker.qml
    qml/components/EmptyState.qml
    qml/components/PageHeader.qml
    qml/components/StatCard.qml
    qml/components/UserChip.qml
    qml/pages/LoginPage.qml
    qml/pages/StudentDashboard.qml
    qml/pages/ActivityResolutionPage.qml
    qml/pages/TeacherDashboard.qml
    qml/pages/ActivityManagementPage.qml
    qml/pages/AttendancePage.qml
    qml/pages/QuestionEditorPage.qml
    qml/pages/GradingPage.qml
    qml/pages/CoursesPage.qml
    qml/pages/StudentsPage.qml
    qml/pages/ReportsPage.qml
    qml/pages/AdminDashboard.qml
    qml/pages/UserManagementPage.qml
    qml/pages/CourseManagementPage.qml
    qml/pages/SubjectManagementPage.qml
    qml/pages/AssignmentsManagementPage.qml
    qml/pages/MaterialPage.qml
    qml/pages/PerfilPage.qml
    qml/pages/RegistroPage.qml
    qml/pages/PeriodosPage.qml
    qml/pages/HorarioPage.qml
    qml/pages/MiHorarioPage.qml
    qml/movil/MainMovil.qml
    qml/movil/LoginMovil.qml
    qml/movil/ShellMovil.qml
    qml/movil/ActividadesMovil.qml
    qml/movil/NotasMovil.qml
    qml/movil/HorarioMovil.qml
    qml/movil/MaterialMovil.qml
    qml/movil/HoyProfesorMovil.qml
    qml/movil/AsistenciaMovil.qml
    qml/movil/CalificarMovil.qml
    qml/movil/EntregasMovil.qml
    qml/movil/DetalleEntregaMovil.qml
    qml/pages/MisNotasPage.qml
    qml/pages/PlanillaNotasPage.qml
)

qt_add_qml_module(appRep
    URI Rep
    VERSION 1.0
    QML_FILES ${QML_FILES}
)

set_target_properties(appRep PROPERTIES
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}
    MACOSX_BUNDLE TRUE
    WIN32_EXECUTABLE TRUE
)

target_link_libraries(appRep
    PRIVATE repcore Qt6::Quick Qt6::QuickControls2 Qt6::Network
)

# --------------------------------------------------------------------------- Android
# APK para teléfonos (interfaz móvil de estudiante y profesor, qml/movil). Ver
# docs/ANDROID.md. Manifiesto, permisos de red local e iconos en android/.
if(ANDROID)
    set_property(TARGET appRep APPEND PROPERTY QT_ANDROID_PACKAGE_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/android)
    set_target_properties(appRep PROPERTIES
        QT_ANDROID_PACKAGE_NAME "co.rep.movil"
        QT_ANDROID_APP_NAME "REP"
        QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
        QT_ANDROID_VERSION_CODE 1
        QT_ANDROID_MIN_SDK_VERSION 28
        QT_ANDROID_TARGET_SDK_VERSION 34)
    set(REP_BUILD_TESTS OFF)
endif()

if(REP_BUILD_LAUNCHER AND NOT ANDROID)
    find_package(SQLite3 REQUIRED)

    set(LAUNCHER_HEADERS
        launcher/LogManager.h
        launcher/SqliteBackupManager.h
        launcher/ConfigManager.h
        launcher/BackendMonitor.h
        launcher/ProcessManager.h
        launcher/LauncherController.h
    )
    set(LAUNCHER_SOURCES
        launcher/LogManager.cpp
        launcher/SqliteBackupManager.cpp
        launcher/ConfigManager.cpp
        launcher/BackendMonitor.cpp
        launcher/ProcessManager.cpp
        launcher/LauncherController.cpp
    )

    # Biblioteca independiente del launcher: solo Qt6::Core, Qt6::Network y SQLite3.
    # No enlaza repcore ni Qt6::Quick para mantener mínima huella en Intel Celeron N4500.
    qt_add_library(replaunchercore STATIC ${LAUNCHER_HEADERS} ${LAUNCHER_SOURCES})
    target_include_directories(replaunchercore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/launcher)
    if(TARGET SQLite3::SQLite3)
        set(REP_SQLITE3_TARGET SQLite3::SQLite3)
    else()
        set(REP_SQLITE3_TARGET SQLite::SQLite3)
    endif()
    target_link_libraries(replaunchercore PUBLIC Qt6::Core Qt6::Network ${REP_SQLITE3_TARGET})

    qt_add_executable(rep-launcher launcher/main.cpp)
    target_compile_definitions(rep-launcher PRIVATE PROJECT_VERSION_STRING="${PROJECT_VERSION}")
    target_link_libraries(rep-launcher PRIVATE replaunchercore)

    if(REP_BUILD_LAUNCHER_GUI)
        qt_add_executable(rep-launcher-gui
            launcher/gui/main.cpp
            launcher/gui/LauncherGuiController.h
            launcher/gui/LauncherGuiController.cpp
        )
        target_compile_definitions(rep-launcher-gui PRIVATE PROJECT_VERSION_STRING="${PROJECT_VERSION}")
        qt_add_qml_module(rep-launcher-gui
            URI RepLauncherGui
            VERSION 1.0
            QML_FILES launcher/gui/LauncherGui.qml
        )
        target_link_libraries(rep-launcher-gui PRIVATE replaunchercore Qt6::Quick Qt6::QuickControls2)
    endif()

    if(REP_BUILD_UPDATER)
        set(UPDATER_HEADERS
            updater/UpdateConfig.h
            updater/GitManager.h
            updater/ChangeAnalyzer.h
            updater/BuildManager.h
            updater/ReleaseManager.h
            updater/DataProtectionManager.h
            updater/UpdateManager.h
            updater/SelfUpdateManager.h
        )
        set(UPDATER_SOURCES
            updater/UpdateConfig.cpp
            updater/GitManager.cpp
            updater/ChangeAnalyzer.cpp
            updater/BuildManager.cpp
            updater/ReleaseManager.cpp
            updater/DataProtectionManager.cpp
            updater/UpdateManager.cpp
            updater/SelfUpdateManager.cpp
        )

        # Biblioteca independiente de REP Update System: reutiliza solo replaunchercore
        # (LogManager, ConfigManager, SqliteBackupManager, BackendMonitor) sin tocar repcore ni appRep.
        qt_add_library(repupdatercore STATIC ${UPDATER_HEADERS} ${UPDATER_SOURCES})
        target_include_directories(repupdatercore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/updater)
        target_link_libraries(repupdatercore PUBLIC Qt6::Core replaunchercore)

        qt_add_executable(rep-updater updater/main.cpp)
        target_compile_definitions(rep-updater PRIVATE PROJECT_VERSION_STRING="${PROJECT_VERSION}")
        target_link_libraries(rep-updater PRIVATE repupdatercore)
    endif()
endif()

if(REP_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    enable_testing()
    add_subdirectory(tests)
endif()

include(GNUInstallDirs)
install(TARGETS appRep
    BUNDLE DESTINATION .
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
if(REP_BUILD_LAUNCHER AND NOT ANDROID)
    install(TARGETS rep-launcher
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
    if(REP_BUILD_LAUNCHER_GUI)
        install(TARGETS rep-launcher-gui
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
    endif()
    if(REP_BUILD_UPDATER)
        install(TARGETS rep-updater
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
    endif()
endif()
