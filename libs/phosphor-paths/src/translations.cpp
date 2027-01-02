// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorPaths/SuiteDirectories.h>
#include <PhosphorPaths/Translations.h>

#include <QCoreApplication>
#include <QLocale>
#include <QLoggingCategory>
#include <QStandardPaths>
#include <QTranslator>

#include <memory>

namespace PhosphorPaths {

namespace {
Q_LOGGING_CATEGORY(lcTranslations, "phosphorpaths.translations", QtInfoMsg)

QString shareDir()
{
    return QCoreApplication::applicationDirPath() + QStringLiteral("/../share/");
}
} // namespace

QStringList appTranslationDirs()
{
    const QString programDir = QCoreApplication::applicationDirPath();
    return {
        shareDir() + appSubdir() + QStringLiteral("/translations"),
        programDir + QStringLiteral("/.."),
        programDir + QStringLiteral("/../translations"),
    };
}

QStringList commonTranslationDirs()
{
    const QString subdir = commonDataSubdir(QStringLiteral("translations"));
    QStringList dirs{shareDir() + subdir};
    const QStringList dataDirs = QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation);
    for (const QString& dataDir : dataDirs) {
        dirs.append(dataDir + QLatin1Char('/') + subdir);
    }
    return dirs;
}

bool installTranslationCatalog(QCoreApplication* app, const QString& name, const QStringList& searchDirs)
{
    Q_ASSERT(app && "installTranslationCatalog() needs the application object");
    if (!app) {
        return false;
    }
    // Owned here until it loads, then by the application it is installed on.
    auto translator = std::make_unique<QTranslator>();
    const QLocale locale;
    for (const QString& dir : searchDirs) {
        if (translator->load(locale, name, QStringLiteral("_"), dir)) {
            translator->setParent(app);
            app->installTranslator(translator.release());
            qCDebug(lcTranslations) << "Loaded" << name << "translations from" << dir << "for locale" << locale.name();
            return true;
        }
    }
    qCDebug(lcTranslations) << "No" << name << "translations found for locale" << locale.name();
    return false;
}

void loadTranslations(QCoreApplication* app, const QStringList& appCatalogs, const QStringList& commonCatalogs)
{
    Q_ASSERT(app && "loadTranslations() must be called after the application object is created");
    if (!app) {
        return;
    }
    const QStringList appDirs = appTranslationDirs();
    for (const QString& name : appCatalogs) {
        installTranslationCatalog(app, name, appDirs);
    }
    const QStringList commonDirs = commonTranslationDirs();
    for (const QString& name : commonCatalogs) {
        installTranslationCatalog(app, name, commonDirs);
    }
}

} // namespace PhosphorPaths
