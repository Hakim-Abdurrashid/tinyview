#pragma once

#include <QColor>
#include <QFileSystemWatcher>
#include <QObject>
#include <QProcess>
#include <QTimer>

class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString accent READ accent NOTIFY changed)
    Q_PROPERTY(QString accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)
    // The accent, lightened where needed so a thin line of it can be seen.
    Q_PROPERTY(QColor trace READ trace NOTIFY changed)
    Q_PROPERTY(QColor window READ window CONSTANT)
    Q_PROPERTY(QColor surface READ surface CONSTANT)
    Q_PROPERTY(QColor control READ control CONSTANT)
    Q_PROPERTY(QColor card READ card CONSTANT)
    Q_PROPERTY(QColor hairline READ hairline CONSTANT)
    Q_PROPERTY(QColor border READ border CONSTANT)
    Q_PROPERTY(QColor ink READ ink CONSTANT)
    Q_PROPERTY(QColor muted READ muted CONSTANT)
    Q_PROPERTY(QColor good READ good CONSTANT)
    Q_PROPERTY(QColor caution READ caution CONSTANT)
    Q_PROPERTY(QColor error READ error CONSTANT)

public:
    explicit Theme(const QString &currentDirectory = {}, QObject *parent = nullptr, const QString &hyprctl = {});
    ~Theme() override;

    QString accent() const { return m_accent; }
    QString accentForeground() const;
    int radius() const { return m_radius; }
    QColor trace() const { return readable(QColor(m_accent), surface(), 4.5); }

    QColor window() const { return "#0e0e10"; }
    QColor surface() const { return "#141416"; }
    QColor control() const { return "#1c1c1f"; }
    QColor card() const { return "#26262a"; }
    QColor hairline() const { return "#2c2c2f"; }
    QColor border() const { return "#56565c"; }
    QColor ink() const { return "#f5f5f7"; }
    QColor muted() const { return "#a8a8ae"; }
    QColor good() const { return "#0aac23"; }
    QColor caution() const { return "#fbb315"; }
    QColor error() const { return "#f06a6b"; }

    static QString readAccent(const QString &path);
    static double contrast(const QColor &a, const QColor &b);
    static QColor readable(QColor color, const QColor &background, double wanted);
    // Makes the font Tinyview carries the one it writes in. Call it before
    // anything is shown.
    static void installFont();

signals:
    void changed();

private:
    void reload();
    void refreshRounding();

    QString m_directory;
    QString m_accent = "#FFD60A";
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QString m_hyprctl;
    int m_radius = 0;
    QProcess m_roundingProcess;
    QTimer m_roundingPoll, m_roundingTimeout;
};
