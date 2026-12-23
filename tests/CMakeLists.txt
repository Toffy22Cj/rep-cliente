# Pruebas automáticas del cliente (QtTest + CTest):  ctest --test-dir build --output-on-failure
function(rep_prueba nombre)
    qt_add_executable(${nombre} ${nombre}.cpp ServidorFalso.h)
    target_link_libraries(${nombre} PRIVATE repcore Qt6::Test)
    add_test(NAME ${nombre} COMMAND ${nombre})
    # Sin pantalla ni llavero del sistema: plataforma offscreen y almacén en memoria
    set_tests_properties(${nombre} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endfunction()

rep_prueba(tst_preguntamodel)
rep_prueba(tst_almacenlocal)
rep_prueba(tst_sincronizacion)
rep_prueba(tst_httpclient)
rep_prueba(tst_descubrimiento)

if(REP_BUILD_LAUNCHER AND NOT ANDROID)
    qt_add_executable(tst_launcher tst_launcher.cpp)
    target_link_libraries(tst_launcher PRIVATE replaunchercore Qt6::Test)
    add_test(NAME tst_launcher COMMAND tst_launcher)
    set_tests_properties(tst_launcher PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        TIMEOUT 120
    )

    if(REP_BUILD_UPDATER)
        qt_add_executable(tst_gitmanager tst_gitmanager.cpp)
        target_link_libraries(tst_gitmanager PRIVATE repupdatercore Qt6::Test)
        add_test(NAME tst_gitmanager COMMAND tst_gitmanager)
        set_tests_properties(tst_gitmanager PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120
        )

        qt_add_executable(tst_buildmanager tst_buildmanager.cpp)
        target_link_libraries(tst_buildmanager PRIVATE repupdatercore Qt6::Test)
        add_test(NAME tst_buildmanager COMMAND tst_buildmanager)
        set_tests_properties(tst_buildmanager PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120
        )

        qt_add_executable(tst_releasemanager tst_releasemanager.cpp)
        target_link_libraries(tst_releasemanager PRIVATE repupdatercore Qt6::Test)
        add_test(NAME tst_releasemanager COMMAND tst_releasemanager)
        set_tests_properties(tst_releasemanager PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120
        )

        qt_add_executable(tst_dataprotection tst_dataprotection.cpp)
        target_link_libraries(tst_dataprotection PRIVATE repupdatercore Qt6::Test)
        add_test(NAME tst_dataprotection COMMAND tst_dataprotection)
        set_tests_properties(tst_dataprotection PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120
        )

        qt_add_executable(tst_updatemanager tst_updatemanager.cpp)
        target_link_libraries(tst_updatemanager PRIVATE repupdatercore Qt6::Test)
        add_test(NAME tst_updatemanager COMMAND tst_updatemanager)
        set_tests_properties(tst_updatemanager PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120
        )

        qt_add_executable(tst_selfupdate tst_selfupdate.cpp)
        target_link_libraries(tst_selfupdate PRIVATE repupdatercore Qt6::Test)
        add_test(NAME tst_selfupdate COMMAND tst_selfupdate)
        set_tests_properties(tst_selfupdate PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            TIMEOUT 120
        )
    endif()
endif()
