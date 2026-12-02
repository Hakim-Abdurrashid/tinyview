#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include "analyzer.h"

// What one run of automatic sweeping and saving is to do.
struct AutoSavePlan {
    qint64 startHz = 0;
    qint64 stopHz = 0;
    double rbwHz = 0; // 0 means auto
    QString name;     // files are name_1.csv, name_2.csv, ...
    QString folder;
    int count = 0;    // 0 means until stopped

    // With a span the run goes through the range in steps of that width. Then
    // count is the number of files of each step, and they are called after the
    // step, in the units the range was typed in, instead of by the name.
    qint64 spanHz = 0;
    QString startUnit = {}, stopUnit = {}, spanUnit = {};
    bool stepping() const { return spanHz > 0; }
};

// A range to make files of, and what they are called. A run that does not step
// has a single one, the whole range.
struct AutoSaveStep {
    qint64 startHz = 0;
    qint64 stopHz = 0;
    QString name;
    int next = 1; // the number of its next file
};

// A run: it has the tinySA set to the plan's range and RBW, and writes every
// whole sweep measured with them as the next numbered file, until it has enough
// or is stopped. It never writes over a file. A run in steps does this for one
// step after another.
//
// The plan's settings stand for as long as the run does. If they are changed on
// the tinySA itself, or it comes back from a power cut with others, they are
// set again, so every file holds the range it is meant to hold.
class AutoSave : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(int saved READ saved NOTIFY changed)
    Q_PROPERTY(int wanted READ wanted NOTIFY changed)
    Q_PROPERTY(QString progressText READ progressText NOTIFY changed)
    // Counts up whenever files may have come or gone.
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    // What the last run used, to start the form with.
    Q_PROPERTY(QString lastName READ lastName CONSTANT)
    Q_PROPERTY(QString lastFolder READ lastFolder CONSTANT)
    Q_PROPERTY(int lastCount READ lastCount CONSTANT)
    Q_PROPERTY(bool lastForever READ lastForever CONSTANT)
    Q_PROPERTY(double lastStartHz READ lastStartHz CONSTANT)
    Q_PROPERTY(double lastStopHz READ lastStopHz CONSTANT)
    Q_PROPERTY(double lastRbwHz READ lastRbwHz CONSTANT)
    Q_PROPERTY(bool lastStepping READ lastStepping CONSTANT)
    // What the last run in steps used. The form goes back to it, because the
    // range the tinySA is set to is only the latest step.
    Q_PROPERTY(double stepsStartHz READ stepsStartHz NOTIFY remembered)
    Q_PROPERTY(double stepsStopHz READ stepsStopHz NOTIFY remembered)
    Q_PROPERTY(QString stepsStartUnit READ stepsStartUnit NOTIFY remembered)
    Q_PROPERTY(QString stepsStopUnit READ stepsStopUnit NOTIFY remembered)
    Q_PROPERTY(double spanHz READ spanHz NOTIFY remembered)
    Q_PROPERTY(QString spanUnit READ spanUnit NOTIFY remembered)

public:
    static constexpr int kMostFiles = 1'000'000;
    static constexpr int kMostSteps = 10'000;

    explicit AutoSave(const QString &settingsFile, const QString &defaultFolder, QObject *parent = nullptr);

    // Checks, each empty when there is nothing wrong.
    static QString cleanName(const QString &typed);
    static QString nameProblem(const QString &name);
    static QString cleanFolder(const QString &typed);
    static QString folderProblem(const QString &folder);
    static QString fileName(const QString &name, int number) { return name + '_' + QString::number(number) + ".csv"; }
    // One more than the highest number already used for each of these names.
    // It goes through the folder once, however many names there are.
    static QVector<int> nextNumbers(const QString &folder, const QStringList &names);
    static int nextNumber(const QString &folder, const QString &name) { return nextNumbers(folder, {name}).first(); }
    // What a plan comes to with the files its folder holds now.
    static QVector<AutoSaveStep> stepsOf(const AutoSavePlan &plan);

    bool active() const { return m_state != Idle; }
    int saved() const { return m_saved; }
    int wanted() const { return m_plan.count * int(m_steps.size()); }
    QString progressText() const;
    int revision() const { return m_revision; }
    const AutoSavePlan &plan() const { return m_plan; }

    QString lastName() const { return m_last.name; }
    QString lastFolder() const { return m_last.folder; }
    int lastCount() const { return m_last.count; }
    bool lastForever() const { return m_lastForever; }
    double lastStartHz() const { return double(m_last.startHz); }
    double lastStopHz() const { return double(m_last.stopHz); }
    double lastRbwHz() const { return m_last.rbwHz; }
    bool lastStepping() const { return m_lastStepping; }
    double stepsStartHz() const { return double(m_lastSteps.startHz); }
    double stepsStopHz() const { return double(m_lastSteps.stopHz); }
    QString stepsStartUnit() const { return m_lastSteps.startUnit; }
    QString stepsStopUnit() const { return m_lastSteps.stopUnit; }
    double spanHz() const { return double(m_lastSteps.spanHz); }
    QString spanUnit() const { return m_lastSteps.spanUnit; }

    void begin(const AutoSavePlan &plan);
    void stop();
    Q_INVOKABLE void refresh(); // look at the folder again
    Q_INVOKABLE QString shorten(const QString &path) const;

    // What the tinySA does, in the order it happens.
    void takeConnection(bool connected);
    void takeSettings(const Settings &settings);
    void takeRangeAnswer(const tsa::Range &asked, const tsa::Range &got);
    void takeRbwAnswer(double askedHz, double gotHz);
    void takeSweep(const Sweep &sweep);

signals:
    void changed();
    void remembered();
    void configure(qint64 startHz, qint64 stopHz, double rbwHz);
    void said(const QString &message, const QString &kind);

private:
    enum State { Idle, Setting, Saving };

    void recall(const QString &defaultFolder);
    void remember();
    void set();
    void confirmed();
    void end(const QString &message, const QString &kind);
    QString tally() const;
    const AutoSaveStep &step() const { return m_steps[m_step]; }

    QString m_settingsFile;
    AutoSavePlan m_last, m_lastSteps;
    bool m_lastForever = false, m_lastStepping = false;

    State m_state = Idle;
    AutoSavePlan m_plan;
    QVector<AutoSaveStep> m_steps;
    int m_step = 0;   // the one being measured
    int m_ofStep = 0; // and how many of its files are saved
    bool m_connected = false;
    bool m_frozen = false;
    QTimer m_again; // in case an answer to the settings never comes
    bool m_rangeSet = false, m_rbwSet = false;
    double m_rbwHz = 0; // the filter in use, also when the plan says auto
    int m_saved = 0;
    QString m_first, m_latest;
    int m_revision = 0;
};

// A path as people write it, with the home folder as "~".
QString shortPath(const QString &path);
// Writes a whole file or none of it. Returns what went wrong, if anything.
QString writeWhole(const QString &path, const QByteArray &text);
