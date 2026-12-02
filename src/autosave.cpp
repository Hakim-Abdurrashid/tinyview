#include "autosave.h"

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QHash>
#include <QSaveFile>
#include <QSettings>
#include <cmath>

QString shortPath(const QString &path) {
    const QString home = QDir::homePath();
    return path == home || path.startsWith(home + '/') ? '~' + path.mid(home.size()) : path;
}

// Written beside the target and then renamed, so a full disk or a crash cannot
// leave half a file or spoil the one that was there.
QString writeWhole(const QString &path, const QByteArray &text) {
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.commit())
        return {};
    return file.errorString();
}

AutoSave::AutoSave(const QString &settingsFile, const QString &defaultFolder, QObject *parent)
    : QObject(parent), m_settingsFile(settingsFile) {
    recall(defaultFolder);
    m_again.setInterval(8000);
    connect(&m_again, &QTimer::timeout, this, [this] {
        if (m_state == Setting && m_connected)
            set();
    });
}

void AutoSave::recall(const QString &defaultFolder) {
    const QSettings settings(m_settingsFile, QSettings::IniFormat);
    m_last.name = settings.value("autoSave/name", "sweep").toString();
    m_last.folder = settings.value("autoSave/folder").toString();
    if (m_last.folder.isEmpty() || !QFileInfo(m_last.folder).isDir())
        m_last.folder = defaultFolder;
    m_last.folder = shortPath(m_last.folder);
    m_last.count = settings.value("autoSave/count", 10).toInt();
    if (m_last.count < 1 || m_last.count > kMostFiles)
        m_last.count = 10;
    m_lastForever = settings.value("autoSave/untilStopped", false).toBool();
    m_last.startHz = settings.value("autoSave/startHz", 0).toLongLong();
    m_last.stopHz = settings.value("autoSave/stopHz", 0).toLongLong();
    m_last.rbwHz = settings.value("autoSave/rbwHz", 0).toDouble();

    // The settings file can be edited by hand, so nothing in it is taken for
    // granted: a unit that does not exist would go into the files' names.
    const auto unit = [&](const char *key, const char *otherwise) {
        const QString name = settings.value(key).toString();
        return QStringList{"GHz", "MHz", "kHz", "Hz"}.contains(name) ? name : QString(otherwise);
    };
    m_lastStepping = settings.value("autoSave/stepping", false).toBool();
    m_lastSteps.startHz = settings.value("autoSave/stepsStartHz", 0).toLongLong();
    m_lastSteps.stopHz = settings.value("autoSave/stepsStopHz", 0).toLongLong();
    m_lastSteps.startUnit = unit("autoSave/stepsStartUnit", "GHz");
    m_lastSteps.stopUnit = unit("autoSave/stepsStopUnit", "GHz");
    m_lastSteps.spanHz = settings.value("autoSave/spanHz", 0).toLongLong();
    if (m_lastSteps.spanHz < tsa::kMinSpanHz)
        m_lastSteps.spanHz = 250'000'000;
    m_lastSteps.spanUnit = unit("autoSave/spanUnit", "GHz");
    if (m_lastSteps.startHz < 0 || m_lastSteps.stopHz <= m_lastSteps.startHz)
        m_lastSteps.startHz = m_lastSteps.stopHz = 0; // none yet
}

void AutoSave::remember() {
    QSettings settings(m_settingsFile, QSettings::IniFormat);
    settings.setValue("autoSave/folder", m_plan.folder);
    settings.setValue("autoSave/rbwHz", m_plan.rbwHz);
    if (m_plan.count > 0)
        settings.setValue("autoSave/count", m_plan.count);
    settings.setValue("autoSave/stepping", m_plan.stepping());
    if (m_plan.stepping()) {
        settings.setValue("autoSave/stepsStartHz", m_plan.startHz);
        settings.setValue("autoSave/stepsStopHz", m_plan.stopHz);
        settings.setValue("autoSave/stepsStartUnit", m_plan.startUnit);
        settings.setValue("autoSave/stepsStopUnit", m_plan.stopUnit);
        settings.setValue("autoSave/spanHz", m_plan.spanHz);
        settings.setValue("autoSave/spanUnit", m_plan.spanUnit);
        m_lastSteps = m_plan;
        emit remembered();
    } else {
        settings.setValue("autoSave/name", m_plan.name);
        settings.setValue("autoSave/untilStopped", m_plan.count == 0);
        settings.setValue("autoSave/startHz", m_plan.startHz);
        settings.setValue("autoSave/stopHz", m_plan.stopHz);
    }
}

// People type the ending or leave it out; either way it is one ".csv".
QString AutoSave::cleanName(const QString &typed) {
    QString name = typed.trimmed();
    if (name.endsWith(".csv", Qt::CaseInsensitive))
        name.chop(4);
    return name.trimmed();
}

QString AutoSave::nameProblem(const QString &name) {
    if (name.isEmpty())
        return tr("Type a file name.");
    for (const QChar c : name)
        if (c == '/' || c.category() == QChar::Other_Control)
            return tr("A file name cannot contain “/”. Choose the folder below instead.");
#ifdef Q_OS_WIN
    for (const QChar c : name)
        if (QStringLiteral("\\:*?\"<>|").contains(c))
            return tr("A file name cannot contain \\ : * ? \" < > or |.");
#endif
    if (name.startsWith('.'))
        return tr("A file name cannot start with a point, which would hide the files.");
    // Linux allows 255 bytes; leave room for the number and the ending.
    if (name.toUtf8().size() > 240)
        return tr("That file name is too long.");
    return {};
}

QString AutoSave::cleanFolder(const QString &typed) {
    QString folder = typed.trimmed();
    if (folder == "~" || folder.startsWith("~/"))
        folder.replace(0, 1, QDir::homePath());
    return folder.isEmpty() ? folder : QDir::cleanPath(folder);
}

QString AutoSave::folderProblem(const QString &folder) {
    if (folder.isEmpty())
        return tr("Choose a folder for the files.");
    if (!folder.startsWith('/'))
        return tr("Type the folder's whole path, starting with “/” or “~”, or press Browse.");
    const QFileInfo info(folder);
    if (!info.exists())
        return tr("That folder does not exist.");
    if (!info.isDir())
        return tr("That is a file, not a folder.");
    if (!info.isWritable())
        return tr("Files cannot be saved in that folder.");
    return {};
}

QVector<int> AutoSave::nextNumbers(const QString &folder, const QStringList &names) {
    QHash<QString, int> next;
    next.reserve(names.size());
    for (const QString &name : names)
        next.insert(name, 1);
    QDirIterator files(folder, QDir::Files | QDir::Dirs | QDir::System | QDir::Hidden | QDir::NoDotAndDotDot);
    while (files.hasNext()) {
        files.next();
        // The name, then "_", then up to nine digits, then ".csv".
        const QString file = files.fileName();
        const qsizetype mark = file.lastIndexOf('_'), digits = file.size() - 4 - (mark + 1);
        if (mark < 0 || digits < 1 || digits > 9 || !file.endsWith(".csv"))
            continue;
        const QStringView number = QStringView(file).mid(mark + 1, digits);
        if (!std::all_of(number.begin(), number.end(), [](QChar c) { return c >= '0' && c <= '9'; }))
            continue;
        const auto found = next.find(file.left(mark));
        if (found != next.end())
            *found = std::max(*found, number.toInt() + 1);
    }
    QVector<int> numbers;
    numbers.reserve(names.size());
    for (const QString &name : names)
        numbers.append(next.value(name));
    return numbers;
}

QVector<AutoSaveStep> AutoSave::stepsOf(const AutoSavePlan &plan) {
    QVector<AutoSaveStep> steps;
    QStringList names;
    const qint64 count = plan.stepping() ? tsa::stepCount(plan.startHz, plan.stopHz, plan.spanHz) : 1;
    for (qint64 i = 0; i < count; ++i) {
        const tsa::Range range = plan.stepping() ? tsa::stepRange(plan.startHz, plan.stopHz, plan.spanHz, i)
                                                 : tsa::Range{plan.startHz, plan.stopHz, 0};
        steps.append({range.startHz, range.stopHz,
                      plan.stepping() ? tsa::rangeName(range, plan.startUnit, plan.stopUnit) : plan.name});
        names.append(steps.last().name);
    }
    const QVector<int> numbers = nextNumbers(plan.folder, names);
    for (qsizetype i = 0; i < steps.size(); ++i)
        steps[i].next = numbers[i];
    return steps;
}

QString AutoSave::shorten(const QString &path) const { return shortPath(path); }

void AutoSave::refresh() {
    ++m_revision;
    emit changed();
}

void AutoSave::begin(const AutoSavePlan &plan) {
    if (active())
        return;
    m_plan = plan;
    m_steps = stepsOf(plan);
    m_step = 0;
    m_ofStep = 0;
    m_saved = 0;
    m_frozen = false;
    m_first.clear();
    m_latest.clear();
    remember();
    set();
}

// Sends the settings of the step. Nothing is saved until the tinySA has
// repeated both of them, and its answers come before any sweep measured with
// them.
void AutoSave::set() {
    m_state = Setting;
    m_rangeSet = m_rbwSet = false;
    m_again.start();
    emit configure(step().startHz, step().stopHz, m_plan.rbwHz);
    emit changed();
}

void AutoSave::confirmed() {
    if (m_state == Setting && m_rangeSet && m_rbwSet) {
        m_state = Saving;
        m_again.stop();
        emit changed();
    }
}

void AutoSave::takeConnection(bool connected) {
    if (connected == m_connected)
        return;
    m_connected = connected;
    if (!active())
        return;
    // It may come back with other settings, or have taken only one of them.
    if (connected)
        set();
    else
        emit changed();
}

void AutoSave::takeRangeAnswer(const tsa::Range &asked, const tsa::Range &got) {
    if (m_state != Setting || asked.startHz != step().startHz || asked.stopHz != step().stopHz)
        return;
    if (got.startHz != asked.startHz || got.stopHz != asked.stopHz) {
        end(tr("The tinySA could not use the range %1 to %2. It set %3 to %4.")
                .arg(tsa::frequencyText(asked.startHz), tsa::frequencyText(asked.stopHz),
                     tsa::frequencyText(got.startHz), tsa::frequencyText(got.stopHz)), "error");
        return;
    }
    m_rangeSet = true;
    confirmed();
}

void AutoSave::takeRbwAnswer(double askedHz, double gotHz) {
    // The range is answered first. An answer before that is to an earlier order,
    // about a step that is over.
    if (m_state != Setting || !m_rangeSet || std::abs(askedHz - m_plan.rbwHz) >= 1)
        return;
    if (gotHz <= 0 || (m_plan.rbwHz > 0 && std::abs(gotHz - m_plan.rbwHz) >= 1)) {
        end(gotHz > 0 ? tr("The tinySA could not use that RBW. It set %1.").arg(tsa::frequencyText(gotHz))
                      : tr("The tinySA did not report its RBW."), "error");
        return;
    }
    m_rbwHz = gotHz;
    m_rbwSet = true;
    confirmed();
}

void AutoSave::takeSettings(const Settings &settings) {
    if (m_state != Saving)
        return; // not running, or the answers to the last order are still due
    if (settings.range.startHz == step().startHz && settings.range.stopHz == step().stopHz
        && std::abs(settings.rbwHz - m_rbwHz) < 1)
        return;
    emit said(tr("The settings were changed on the tinySA. Auto save has set them back."), "notice");
    set();
}

void AutoSave::takeSweep(const Sweep &sweep) {
    if (m_state != Saving)
        return;
    AutoSaveStep &step = m_steps[m_step];
    if (sweep.range.startHz != step.startHz || sweep.range.stopHz != step.stopHz
        || std::abs(sweep.rbwHz - m_rbwHz) >= 1) {
        set();
        return;
    }
    // What may not be a whole sweep, or is not a new one, is not worth a file.
    m_frozen = sweep.frozen;
    if (!sweep.sure || sweep.frozen) {
        emit changed();
        return;
    }
    // Someone else may have made a file of that name since; it stays.
    while (QFileInfo::exists(m_plan.folder + '/' + fileName(step.name, step.next)))
        ++step.next;
    const QString file = fileName(step.name, step.next);
    const QString problem = writeWhole(m_plan.folder + '/' + file, tsa::csvText(sweep.hz, sweep.dbm));
    if (!problem.isEmpty()) {
        end(tr("%1 was not saved: %2.").arg(file, problem), "error");
        return;
    }
    ++step.next;
    ++m_saved;
    ++m_ofStep;
    ++m_revision;
    if (m_first.isEmpty())
        m_first = file;
    m_latest = file;
    if (m_plan.count == 0 || m_ofStep < m_plan.count) {
        emit changed();
    } else if (m_step + 1 < m_steps.size()) {
        ++m_step;
        m_ofStep = 0;
        set();
    } else {
        end(tr("Auto save is finished."), "good");
    }
}

void AutoSave::stop() {
    if (active())
        end(tr("Auto save was stopped."), "good");
}

void AutoSave::end(const QString &message, const QString &kind) {
    m_state = Idle;
    m_again.stop();
    ++m_revision;
    emit changed();
    emit said(message + ' ' + tally(), kind);
}

QString AutoSave::tally() const {
    const QString folder = shortPath(m_plan.folder);
    if (m_saved == 0)
        return tr("No file was saved.");
    if (m_saved == 1)
        return tr("Saved %1 in %2").arg(m_latest, folder);
    return tr("Saved %1 files, %2 to %3, in %4").arg(QString::number(m_saved), m_first, m_latest, folder);
}

QString AutoSave::progressText() const {
    if (!active())
        return {};
    QString so = m_plan.count > 0 ? tr("%1 of %2 files saved").arg(m_saved).arg(wanted())
               : m_saved == 1 ? tr("1 file saved") : tr("%1 files saved").arg(m_saved);
    if (m_plan.stepping())
        so = tr("step %1 of %2, %3 to %4, %5").arg(QString::number(m_step + 1), QString::number(m_steps.size()),
                 tsa::textIn(step().startHz, m_plan.startUnit), tsa::textIn(step().stopHz, m_plan.stopUnit), so);
    const QString latest = m_latest.isEmpty() ? QString() : tr(", the latest is %1").arg(m_latest);
    if (!m_connected)
        return tr("Auto save: waiting for the tinySA, %1").arg(so) + latest;
    if (m_state == Setting)
        return (m_plan.stepping() ? tr("Auto save: setting %1") : tr("Auto save: setting the range and RBW, %1")).arg(so) + latest;
    if (m_frozen)
        return tr("Auto save: the tinySA's trace is not changing, so nothing new is saved. Check FREEZE in its TRACE menu. %1").arg(so) + latest;
    return tr("Auto save: %1").arg(so) + latest;
}
