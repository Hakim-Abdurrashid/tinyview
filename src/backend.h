#pragma once

#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QTimer>
#include <QVariantMap>
#include <memory>

#include "analyzer.h"
#include "autosave.h"
#include "filepicker.h"

// Every measured point as a row of numbers, for the table beside the plot.
class PointModel : public QAbstractListModel {
    Q_OBJECT

public:
    enum Role { Number = Qt::UserRole + 1, Frequency, Power, IsPeak };

    using QAbstractListModel::QAbstractListModel;
    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(m_sweep.dbm.size()); }
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void show(const Sweep &sweep, int peak);

private:
    Sweep m_sweep;
    int m_peak = -1;
};

// Everything the window shows and can change, and what each part of it means.
class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool connected READ connected NOTIFY stateChanged)
    Q_PROPERTY(bool sweeping READ sweeping NOTIFY stateChanged)
    Q_PROPERTY(bool held READ held NOTIFY stateChanged)
    Q_PROPERTY(QString status READ status NOTIFY stateChanged)
    Q_PROPERTY(QString problem READ problem NOTIFY stateChanged)
    Q_PROPERTY(QString waitingFor READ waitingFor NOTIFY sweepChanged)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    Q_PROPERTY(bool showProgress READ showProgress NOTIFY progressChanged)

    Q_PROPERTY(double startHz READ startHz NOTIFY settingsChanged)
    Q_PROPERTY(double stopHz READ stopHz NOTIFY settingsChanged)
    Q_PROPERTY(QString rbwLabel READ rbwLabel NOTIFY settingsChanged)
    Q_PROPERTY(int rbwIndex READ rbwIndex NOTIFY settingsChanged)
    Q_PROPERTY(QVariantMap readings READ readings NOTIFY sweepChanged)

    Q_PROPERTY(bool hasSweep READ hasSweep NOTIFY sweepChanged)
    Q_PROPERTY(bool outdated READ outdated NOTIFY sweepChanged)
    Q_PROPERTY(PointModel *points READ points CONSTANT)

    Q_PROPERTY(bool axisAuto READ axisAuto NOTIFY axisChanged)
    Q_PROPERTY(double axisTop READ axisTop NOTIFY axisChanged)
    Q_PROPERTY(double axisBottom READ axisBottom NOTIFY axisChanged)

    Q_PROPERTY(bool canSave READ canSave NOTIFY sweepChanged)
    Q_PROPERTY(AutoSave *autoSave READ autoSave CONSTANT)
    // The RBW as it is set: 0 for auto, and below 0 while it is not known.
    Q_PROPERTY(double rbwSetting READ rbwSetting NOTIFY settingsChanged)

    Q_PROPERTY(QString message READ message NOTIFY messageChanged)
    Q_PROPERTY(QString messageKind READ messageKind NOTIFY messageChanged)

public:
    // The settings file remembers the folder last saved to; tests use their own.
    explicit Backend(std::function<QString()> finder = {}, const QString &settingsFile = {}, QObject *parent = nullptr);
    ~Backend() override;
    void start() { m_analyzer.start(); }
    void setPicker(std::unique_ptr<FilePicker> picker);

    bool connected() const { return m_state == Analyzer::Sweeping || m_state == Analyzer::Paused; }
    bool sweeping() const { return m_state == Analyzer::Sweeping; }
    bool held() const { return m_held; }
    QString status() const;
    QString problem() const;
    QString waitingFor() const;
    double progress() const;
    bool showProgress() const;

    double startHz() const { return double(m_settings.range.startHz); }
    double stopHz() const { return double(m_settings.range.stopHz); }
    tsa::Range range() const { return m_settings.range; }
    QString rbwLabel() const;
    int rbwIndex() const;
    QVariantMap readings() const;

    bool hasSweep() const { return !m_sweep.dbm.isEmpty(); }
    // A setting changed and no sweep has been measured with it yet.
    bool outdated() const;
    const Sweep &sweep() const { return m_sweep; }
    PointModel *points() { return &m_points; }
    int peakPoint() const { return m_peak; }
    double floorDbm() const { return m_floor; }

    bool axisAuto() const { return m_axisAuto; }
    double axisTop() const { return m_axisTop; }
    double axisBottom() const { return m_axisBottom; }

    // What is on the screen can be saved, even after the tinySA is unplugged.
    bool canSave() const { return hasSweep() && !outdated(); }

    AutoSave *autoSave() { return &m_auto; }
    double rbwSetting() const { return m_rbwAuto ? 0 : m_settings.rbwHz > 0 ? m_settings.rbwHz : -1; }

    QString message() const { return m_message; }
    QString messageKind() const { return m_messageKind; }

    // In the unit given, or the one that suits it best.
    Q_INVOKABLE QVariantMap frequencyParts(double hz, const QString &unit = {}) const;
    Q_INVOKABLE QString rangeProblem(const QString &start, const QString &startUnit,
                                     const QString &stop, const QString &stopUnit) const;
    Q_INVOKABLE QString rangeCaution(const QString &start, const QString &startUnit,
                                     const QString &stop, const QString &stopUnit) const;
    Q_INVOKABLE bool applyRange(const QString &start, const QString &startUnit,
                                const QString &stop, const QString &stopUnit);
    Q_INVOKABLE QVariantList rbwOptions() const;
    Q_INVOKABLE void setRbw(double rbwHz);
    Q_INVOKABLE void toggleHold();
    Q_INVOKABLE void fitAxis();
    Q_INVOKABLE QString setAxis(const QString &top, const QString &bottom);
    Q_INVOKABLE void clearMessage() { say({}, {}); }
    Q_INVOKABLE void saveCsv();

    // Auto save. The form holds what is in its boxes: start, startUnit, stop,
    // stopUnit, rbw (0 for auto), folder, count, and either name and
    // untilStopped, or with stepping also span and spanUnit.
    //
    // What that would do: "problem" and the "field" it is in, "caution", "text",
    // "names", and whether it can start ("ok").
    Q_INVOKABLE QVariantMap planAutoSave(const QVariantMap &form, bool connected) const;
    Q_INVOKABLE bool startAutoSave(const QVariantMap &form);
    Q_INVOKABLE void stopAutoSave() { m_auto.stop(); }
    Q_INVOKABLE void chooseFolder(const QString &current);
    Q_INVOKABLE QVariantList rbwOptionsFor(const QVariantMap &form) const;
    Q_INVOKABLE QString rbwName(double rbwHz) const;

    // What a part of the window means, and what it says right now.
    Q_INVOKABLE QVariantMap describe(const QString &key, const QVariant &arg = {}) const;
    QStringList definedKeys() const { return m_glossary.keys(); }

signals:
    void stateChanged();
    void settingsChanged();
    void sweepChanged();
    void progressChanged();
    void axisChanged();
    void messageChanged();
    void folderChosen(const QString &folder);

private:
    void takeState(int state, const QString &detail);
    void takeSettings(const Settings &settings);
    void takeSweep(const Sweep &sweep);
    void autoAxis();
    void say(const QString &message, const QString &kind, int ms = 0);
    bool refusedWhileSaving();
    QString readForm(const QVariantMap &form, AutoSavePlan *plan, QString *field) const;
    QString spanProblem(const AutoSavePlan &plan) const;
    QVariantList rbwOptionsIn(const tsa::Range &range) const;
    void writeCsv(QString path);
    QString saveFolder() const;
    double estimate(const tsa::Range &range, double rbwHz) const;
    QString nowLine(const QString &key, const QVariant &arg) const;
    QString pointLine(int point) const;
    QString spacingText() const;
    void loadGlossary();

    Analyzer m_analyzer;
    PointModel m_points;
    QHash<QString, QPair<QString, QString>> m_glossary;

    int m_state = Analyzer::Searching;
    QString m_detail;
    bool m_held = false;
    QString m_firmware, m_hardware, m_path;
    Settings m_settings;
    bool m_rbwAuto = false;
    bool m_rbwAsked = false;

    Sweep m_sweep;
    int m_peak = -1;
    double m_floor = 0;
    int m_interrupted = 0;

    QTimer m_progressTimer;
    QElapsedTimer m_sweepClock;
    double m_expected = 0;

    bool m_axisAuto = true;
    double m_axisTop = -50, m_axisBottom = -100;
    int m_axisTooTall = 0;

    std::unique_ptr<FilePicker> m_picker;
    QString m_settingsFile;
    AutoSave m_auto;
    bool m_autoRange = false, m_autoRbw = false; // answers still due to the run's orders
    Sweep m_toSave; // as it was when Save was pressed

    QString m_message, m_messageKind;
    QTimer m_messageTimer;
};
