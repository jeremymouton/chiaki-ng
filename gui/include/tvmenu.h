#pragma once

#include <QObject>
#include <QJsonObject>
#include <memory>

class QKeyEvent;
class QmlMainWindow;

class TvMenu : public QObject {
    Q_OBJECT
public:
    TvMenu(QmlMainWindow* window, QObject* root);
    ~TvMenu() override;
    bool handleKey(QKeyEvent* event);
    bool pictureOpen() const;
    bool ready() const;
    bool toggle();
    void removeRoute(const QString& id);
    void receive(const QJsonObject& message);
    void webProcessEnded();

public slots:
    void refresh();

protected:
    bool eventFilter(QObject* object, QEvent* event) override;

private:
    struct Impl;
    std::unique_ptr<Impl> d;
    void layout();
    void showView();
    void hidePicture(const QString &input = {});
    void closePicture(bool keep = false);
    void sendState();
    void applyPicture(bool original);
    bool writeSetting(const QString& key, const QJsonValue& value);
};
