#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>

#include "viewmodels/LoginViewModel.h"
#include "viewmodels/EstudianteViewModel.h"
#include "viewmodels/ProfesorViewModel.h"
#include "viewmodels/ReportsViewModel.h"
#include "viewmodels/AdminViewModel.h"
#include "models/PreguntaModel.h"
#include "api/ApiCliente.h"
#include "core/SessionManager.h"
#include "core/Sincronizacion.h"
#include "core/Descubrimiento.h"
#include "core/security/SecureTokenStorage.h"
#ifdef REP_USAR_KEYCHAIN
#include "core/security/QtKeychainCredentialStore.h"
#endif
#include "core/security/ArchivoPrivadoCredentialStore.h"

int main(int argc, char *argv[])
{
#ifdef Q_OS_ANDROID
    // El driver OpenGL ES de PowerVR (visto en BXM-8-256, Android 15) restaura mal los shaders
    // que Qt guarda en disco: desde el segundo arranque las listas salen con cuadrantes de
    // colores y el texto roto. Sin esa caché se compilan en cada arranque y se ven bien.
    // No usar el renderizador Software: en Android no crea el contexto y queda en gris.
    QCoreApplication::setAttribute(Qt::AA_DisableShaderDiskCache);
#endif
    QGuiApplication app(argc, argv);
    // Necesarios para que QSettings use una ubicación estable (perfil de sesión, URL de API)
    QGuiApplication::setOrganizationName(QStringLiteral("REP"));
    QGuiApplication::setOrganizationDomain(QStringLiteral("rep.local"));
    QGuiApplication::setApplicationName(QStringLiteral("REP Cliente"));
    QGuiApplication::setApplicationVersion(QStringLiteral(PROJECT_VERSION_STRING));

    // Estilo base sobre el que se aplica el tema propio (qml/theme/Theme.qml)
    QQuickStyle::setStyle(QStringLiteral("Basic"));

#ifdef REP_USAR_KEYCHAIN
    // Escritorio: el token JWT se guarda en el llavero del sistema operativo
    Rep::SecureTokenStorage::instance().setBackend(
        std::make_unique<Rep::Security::QtKeychainCredentialStore>());
#else
    // Android: almacenamiento privado de la app
    Rep::SecureTokenStorage::instance().setBackend(
        std::make_unique<Rep::Security::ArchivoPrivadoCredentialStore>());
#endif

    Rep::SessionManager &sessionManager = Rep::SessionManager::instance();
    Rep::LoginViewModel loginViewModel;
    Rep::EstudianteViewModel estudianteViewModel;
    Rep::ProfesorViewModel profesorViewModel;
    Rep::ReportsViewModel reportsViewModel;
    Rep::AdminViewModel adminViewModel;
    Rep::ApiCliente apiCliente;

    QQmlApplicationEngine engine;
    qmlRegisterType<Rep::PreguntaModel>("Rep", 1, 0, "PreguntaModel");
    qRegisterMetaType<Rep::ActividadConPreguntasDTO>("ActividadConPreguntasDTO");

    QQmlContext *context = engine.rootContext();
    context->setContextProperty("sessionManager", &sessionManager);
    context->setContextProperty("loginViewModel", &loginViewModel);
    context->setContextProperty("estudianteViewModel", &estudianteViewModel);
    context->setContextProperty("profesorViewModel", &profesorViewModel);
    context->setContextProperty("reportsViewModel", &reportsViewModel);
    context->setContextProperty("adminViewModel", &adminViewModel);
    // Cliente genérico de la API para las páginas QML (archivos, preguntas, material)
    context->setContextProperty("api", &apiCliente);
    // Estado de conexión y envíos pendientes (modo sin conexión)
    context->setContextProperty("sincronizacion", &Rep::Sincronizacion::instance());
    // Busca el servidor en la red (LAN, Wi-Fi, red propia, Bluetooth PAN) y escucha sus anuncios
    context->setContextProperty("descubrimiento", &Rep::Descubrimiento::instance());
    Rep::Descubrimiento::instance().iniciar();

    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed,
        &app, []() { QCoreApplication::exit(-1); },
        Qt::QueuedConnection);

    // Teléfonos (Android) usan la interfaz táctil de estudiante y profesor. En escritorio
    // se puede probar con REP_MOVIL=1.
#ifdef Q_OS_ANDROID
    const bool movil = true;
#else
    const bool movil = qEnvironmentVariable("REP_MOVIL") == QLatin1String("1");
#endif
    engine.loadFromModule("Rep", movil ? "MainMovil" : "Main");
    if (engine.rootObjects().isEmpty())
        return -1;

    return app.exec();
}
