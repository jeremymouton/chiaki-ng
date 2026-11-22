#include "settings.h"
#include <QCoreApplication>
#include <QDebug>
#include <QTemporaryDir>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir directory;
    if (!directory.isValid()) return 1;
    QCoreApplication::setOrganizationName(QStringLiteral("ChiakiPictureTest"));
    QCoreApplication::setApplicationName(QStringLiteral("picture"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());

    Settings preferences("");
    preferences.SetPlaceboUpscaler(PlaceboUpscaler::Lanczos);
    preferences.SetDisplayTargetPeak(300);
    preferences.SetFrameGenerationTarget(0);
    preferences.SetFrameGenerationMethod(FrameGenerationMethod::Motion);
    QSettings renderer(QCoreApplication::organizationName(), QStringLiteral("pl_render_params"));
    QSettings profile(QCoreApplication::organizationName(), QCoreApplication::applicationName());
    auto check = [](bool condition, const char *message) {
        if (!condition) qCritical() << message;
        return condition;
    };

    preferences.BeginPictureTrial();
    preferences.SetPlaceboUpscaler(PlaceboUpscaler::Bilinear);
    preferences.SetDisplayTargetPeak(450);
    preferences.SetFrameGenerationTarget(60);
    preferences.SetFrameGenerationMethod(FrameGenerationMethod::CameraPan);
    if (!check(preferences.GetPlaceboValues().value("upscaler") == "bilinear"
               && preferences.GetFrameGenerationMethod() == FrameGenerationMethod::CameraPan
               && preferences.GetFrameGenerationTarget() == 60 && preferences.GetDisplayTargetPeak() == 450, "Preview values did not reach the renderer")
        || !check(renderer.value("placebo_settings/upscaler") == "lanczos"
                  && profile.value("settings/display_target_peak") == 300, "Preview modified saved preferences"))
        return 1;

    Settings observer("");
    if (!check(observer.GetFrameGenerationTarget() == 0 && observer.GetFrameGenerationMethod() == FrameGenerationMethod::Motion, "Motion preview leaked to storage")) return 1;
    preferences.CompareSavedPicture(true);
    if (!check(preferences.GetPlaceboUpscaler() == PlaceboUpscaler::Lanczos
               && preferences.GetFrameGenerationTarget() == 0 && preferences.GetFrameGenerationMethod() == FrameGenerationMethod::Motion && preferences.GetDisplayTargetPeak() == 300, "Comparison failed to restore saved values"))
        return 1;
    preferences.CompareSavedPicture(false);
    if (!check(preferences.GetPlaceboUpscaler() == PlaceboUpscaler::Bilinear, "Lost trial during comparison"))
        return 1;
    preferences.EndPictureTrial(false);
    if (!check(preferences.GetPlaceboUpscaler() == PlaceboUpscaler::Lanczos, "Undo retained trial values"))
        return 1;

    preferences.BeginPictureTrial();
    preferences.SetPlaceboUpscaler(PlaceboUpscaler::Bilinear);
    preferences.SetDisplayTargetPeak(600);
    preferences.SetFrameGenerationTarget(90);
    preferences.SetFrameGenerationMethod(FrameGenerationMethod::Blend);
    preferences.EndPictureTrial(true);
    Settings reopened("");
    return check(reopened.GetPlaceboUpscaler() == PlaceboUpscaler::Bilinear
                 && reopened.GetFrameGenerationTarget() == 90 && reopened.GetFrameGenerationMethod() == FrameGenerationMethod::Blend && reopened.GetDisplayTargetPeak() == 600, "Kept values did not survive reopening") ? 0 : 1;
}
