#include "backend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QSettings>
#include <QStandardPaths>
#include <cmath>

static const QChar kSpace(0x00a0);
static const QChar kMinus(0x2212);

QVariant PointModel::data(const QModelIndex &index, int role) const {
    const int i = index.row();
    if (i < 0 || i >= m_sweep.dbm.size())
        return {};
    switch (role) {
    case Number: return i + 1;
    case Frequency: return tsa::pointText(m_sweep.hz[i], m_sweep.range);
    case Power: return std::isfinite(m_sweep.dbm[i]) ? tsa::powerText(m_sweep.dbm[i]) + kSpace + "dBm" : QStringLiteral("–");
    case IsPeak: return i == m_peak;
    }
    return {};
}

QHash<int, QByteArray> PointModel::roleNames() const {
    return {{Number, "number"}, {Frequency, "frequency"}, {Power, "power"}, {IsPeak, "isPeak"}};
}

void PointModel::show(const Sweep &sweep, int peak) {
    // Keep the rows when only the numbers change, so the list does not jump.
    const bool sameRows = sweep.dbm.size() == m_sweep.dbm.size();
    if (!sameRows)
        beginResetModel();
    m_sweep = sweep;
    m_peak = peak;
    if (!sameRows)
        endResetModel();
    else if (rowCount() > 0)
        emit dataChanged(index(0), index(rowCount() - 1));
}

Backend::Backend(std::function<QString()> finder, const QString &settingsFile, QObject *parent)
    : QObject(parent), m_analyzer(std::move(finder)),
      m_settingsFile(!settingsFile.isEmpty() ? settingsFile
                     : QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + "/tinyview/tinyview.ini"),
      m_auto(m_settingsFile, saveFolder()) {
    loadGlossary();
    m_progressTimer.setInterval(100);
    connect(&m_progressTimer, &QTimer::timeout, this, &Backend::progressChanged);
    m_messageTimer.setSingleShot(true);
    connect(&m_messageTimer, &QTimer::timeout, this, [this] { say({}, {}); });

    connect(&m_analyzer, &Analyzer::stateChanged, this, &Backend::takeState);
    connect(&m_analyzer, &Analyzer::identified, this, [this](const QString &firmware, const QString &hardware, const QString &path) {
        m_firmware = firmware;
        m_hardware = hardware;
        m_path = path;
        m_rbwAuto = false;
        emit stateChanged();
    });
    connect(&m_analyzer, &Analyzer::settingsChanged, this, &Backend::takeSettings);
    connect(&m_analyzer, &Analyzer::sweepDone, this, &Backend::takeSweep);
    connect(&m_analyzer, &Analyzer::sweepStarted, this, [this](double expected) {
        m_expected = expected;
        m_sweepClock.start();
        m_progressTimer.start();
        emit progressChanged();
    });
    connect(&m_analyzer, &Analyzer::sweepsInterrupted, this, [this](int inARow) {
        m_interrupted = inARow;
        emit stateChanged();
    });
    connect(&m_auto, &AutoSave::configure, this, [this](qint64 startHz, qint64 stopHz, double rbwHz) {
        m_autoRange = m_autoRbw = true;
        m_analyzer.setStrict(true); // before the first sweep that counts
        m_analyzer.configure(startHz, stopHz, rbwHz);
    });
    connect(&m_auto, &AutoSave::said, this, [this](const QString &message, const QString &kind) {
        // How a run ended stays until something else happens: it may have ended
        // long before anyone looks.
        say(message, kind, kind == "notice" ? 10000 : -1);
    });
    connect(&m_auto, &AutoSave::changed, this, [this] {
        m_analyzer.setStrict(m_auto.active());
        emit stateChanged();
    });
    connect(&m_analyzer, &Analyzer::rangeAnswered, this, [this](const tsa::Range &asked, const tsa::Range &got) {
        if (m_autoRange || m_auto.active()) {
            m_autoRange = false;
            m_auto.takeRangeAnswer(asked, got);
            return;
        }
        if (asked.startHz == got.startHz && asked.stopHz == got.stopHz)
            say(tr("Range set to %1 to %2, confirmed by the tinySA.")
                    .arg(tsa::frequencyText(got.startHz), tsa::frequencyText(got.stopHz)), "good");
        else
            say(tr("The tinySA could not use that range. It set %1 to %2.")
                    .arg(tsa::frequencyText(got.startHz), tsa::frequencyText(got.stopHz)), "caution");
    });
    connect(&m_analyzer, &Analyzer::rbwAnswered, this, [this](double asked, double got) {
        m_rbwAuto = asked <= 0;
        m_rbwAsked = true;
        if (m_autoRbw || m_auto.active()) {
            m_autoRbw = false;
            m_auto.takeRbwAnswer(asked, got);
            emit settingsChanged();
            return;
        }
        if (got <= 0)
            say(tr("The tinySA did not report its RBW."), "caution");
        else if (m_rbwAuto)
            say(tr("RBW set to Auto. The tinySA chose %1.").arg(tsa::frequencyText(got)), "good");
        else if (std::abs(asked - got) < 1)
            say(tr("RBW set to %1, confirmed by the tinySA.").arg(tsa::frequencyText(got)), "good");
        else
            say(tr("The tinySA could not use that RBW. It set %1.").arg(tsa::frequencyText(got)), "caution");
        emit settingsChanged();
    });
}

Backend::~Backend() { m_analyzer.finish(); }

void Backend::loadGlossary() {
    QFile file(":/definitions.json");
    if (!file.open(QIODevice::ReadOnly))
        return;
    const QJsonObject all = QJsonDocument::fromJson(file.readAll()).object();
    for (auto it = all.begin(); it != all.end(); ++it) {
        const QJsonObject entry = it.value().toObject();
        QString term = entry.value("term").toString();
#ifdef Q_OS_MACOS
        term.replace("Ctrl+", "⌘"); // the Save shortcut is Command-S on a Mac
#endif
        m_glossary.insert(it.key(), {term, entry.value("text").toString()});
    }
}

void Backend::takeState(int state, const QString &detail) {
    const bool was = connected();
    m_state = state;
    m_detail = detail;
    if (was && !connected() && m_messageKind != "error")
        say({}, {}); // whatever was confirmed or under way no longer is
    if (state != Analyzer::Sweeping) {
        m_progressTimer.stop();
        m_sweepClock.invalidate();
    }
    m_auto.takeConnection(connected());
    emit stateChanged();
    emit progressChanged();
    if (was != connected())
        emit sweepChanged();
}

void Backend::takeSettings(const Settings &settings) {
    const bool rbwMoved = settings.rbwHz != m_settings.rbwHz;
    const bool first = m_settings.range.points == 0;
    m_settings = settings;
    // The tinySA says which filter it uses but not whether it picked that
    // filter itself. One that moved without being asked for, to exactly what
    // Auto would choose, was picked by Auto.
    if (rbwMoved && !m_rbwAsked && !first)
        m_rbwAuto = std::abs(settings.rbwHz - tsa::autoRbwHz(settings.range.spacingHz())) < 1;
    m_rbwAsked = false;
    m_auto.takeSettings(settings);
    emit settingsChanged();
    emit sweepChanged();
}

void Backend::takeSweep(const Sweep &sweep) {
    if (m_sweep.range != sweep.range || m_sweep.rbwHz != sweep.rbwHz)
        m_axisTooTall = 1000; // a new picture may fit its axis afresh at once
    m_sweep = sweep;
    m_peak = -1;
    for (int i = 0; i < sweep.dbm.size(); ++i)
        if (std::isfinite(sweep.dbm[i]) && (m_peak < 0 || sweep.dbm[i] > sweep.dbm[m_peak]))
            m_peak = i;
    m_floor = tsa::median(sweep.dbm);
    if (m_interrupted) {
        m_interrupted = 0;
        emit stateChanged();
    }
    m_progressTimer.stop();
    m_sweepClock.invalidate();
    autoAxis();
    m_points.show(m_sweep, m_peak);
    m_auto.takeSweep(m_sweep);
    emit sweepChanged();
    emit progressChanged();
}

QString Backend::status() const {
    switch (m_state) {
    case Analyzer::Sweeping: return m_held ? tr("Pausing") : tr("Sweeping");
    case Analyzer::Paused: return tr("Paused");
    case Analyzer::Silent: return tr("Not answering");
    case Analyzer::CannotOpen: return tr("Not available");
    default: return tr("Not connected");
    }
}

QString Backend::problem() const {
    switch (m_state) {
    case Analyzer::Searching:
        return tr("No tinySA found. Connect it with a USB cable that carries data, and switch it on.");
    case Analyzer::CannotOpen:
        return m_detail;
    case Analyzer::Silent:
        return tr("The tinySA is connected but not answering. If a menu or number pad is open on its screen, close it.");
    }
    if (m_interrupted >= 5)
        return tr("The tinySA keeps stopping before the sweep ends. Check that it is in spectrum analyzer mode and that no menu is open on its screen.");
    return {};
}

bool Backend::outdated() const {
    return hasSweep() && (m_sweep.range != m_settings.range || m_sweep.rbwHz != m_settings.rbwHz);
}

QString Backend::waitingFor() const {
    if (!connected() || (hasSweep() && !outdated()) || m_settings.range.points == 0)
        return {};
    if (m_settings.range.stopHz <= m_settings.range.startHz)
        return tr("The tinySA is on a single frequency. Set a start below the stop to see a range.");
    return tr("Measuring %1 to %2. The first sweep takes about %3.")
        .arg(tsa::frequencyText(m_settings.range.startHz), tsa::frequencyText(m_settings.range.stopHz),
             tsa::durationText(estimate(m_settings.range, m_settings.rbwHz)));
}

double Backend::progress() const {
    if (!m_sweepClock.isValid() || m_expected <= 0)
        return 0;
    // Never claims to be finished before the tinySA says so.
    return std::min(0.99, m_sweepClock.elapsed() / 1000.0 / m_expected);
}

bool Backend::showProgress() const { return m_sweepClock.isValid() && m_expected > 1; }

double Backend::estimate(const tsa::Range &range, double rbwHz) const {
    const double rough = tsa::estimateSeconds(range, rbwHz);
    // A real sweep of this range beats the rule of thumb: scale from it.
    if (hasSweep() && m_sweep.range == range && m_sweep.seconds > 0)
        return m_sweep.seconds * rough / tsa::estimateSeconds(range, m_sweep.rbwHz);
    return rough;
}

QString Backend::rbwLabel() const {
    if (m_settings.rbwHz <= 0)
        return QStringLiteral("–");
    const QString actual = tsa::frequencyText(m_settings.rbwHz);
    return m_rbwAuto ? tr("Auto, %1").arg(actual) : actual;
}

int Backend::rbwIndex() const {
    if (m_rbwAuto)
        return 0;
    const auto &filters = tsa::rbwFilters();
    for (int i = 0; i < filters.size(); ++i)
        if (std::abs(filters[i] - m_settings.rbwHz) < 1)
            return i + 1;
    return -1;
}

QVariantList Backend::rbwOptions() const {
    return rbwOptionsIn(m_settings.range);
}

QVariantList Backend::rbwOptionsIn(const tsa::Range &range) const {
    QVariantList options;
    const double autoHz = tsa::autoRbwHz(range.spacingHz());
    options.append(QVariantMap{{"hz", 0.0}, {"label", tr("Auto")},
                               {"time", tsa::durationText(estimate(range, autoHz))}});
    for (const double filter : tsa::rbwFilters())
        options.append(QVariantMap{{"hz", filter}, {"label", tsa::frequencyText(filter)},
                                   {"time", tsa::durationText(estimate(range, filter))}});
    return options;
}

QString Backend::spacingText() const {
    const double spacing = m_settings.range.spacingHz();
    const int decimals = spacing >= 1e3 ? 3 : 0;
    return tsa::frequencyText(spacing, decimals);
}

QVariantMap Backend::readings() const {
    const auto pair = [](const QString &number, const QString &unit) {
        return QVariantMap{{"number", number}, {"unit", unit}};
    };
    const auto frequency = [&](double hz, int decimals) {
        const auto parts = tsa::frequencyParts(hz, decimals);
        return pair(parts.number, parts.unit);
    };
    const QVariantMap none = pair(QStringLiteral("–"), {});
    QVariantMap all;
    const tsa::Range range = m_settings.range;
    const bool known = range.points > 0;
    all["center"] = known ? frequency(range.startHz + (range.stopHz - range.startHz) / 2.0, 6) : none;
    all["span"] = known ? frequency(range.stopHz - range.startHz, 6) : none;
    all["points"] = known ? pair(QString::number(range.points), {}) : none;
    all["spacing"] = known ? frequency(range.spacingHz(), range.spacingHz() >= 1e3 ? 3 : 0) : none;
    all["readings"] = known && m_settings.rbwHz > 0
        ? pair(QString::number(tsa::readingsPerPoint(range.spacingHz(), m_settings.rbwHz)), {}) : none;
    all["attenuation"] = known ? pair(tsa::powerText(m_settings.attenuationDb, 0), "dB") : none;
    all["battery"] = m_settings.batteryMv > 0 ? pair(QString::number(m_settings.batteryMv / 1000.0, 'f', 2), "V") : none;
    // Numbers from a sweep made with other settings would pass for new ones.
    const bool fresh = hasSweep() && !outdated();
    if (fresh) {
        const auto parts = tsa::durationText(m_sweep.seconds).split(kSpace);
        all["sweeptime"] = pair(parts.value(0), parts.value(1));
    } else {
        all["sweeptime"] = none;
    }
    all["peakPower"] = fresh && m_peak >= 0 ? pair(tsa::powerText(m_sweep.dbm[m_peak]), "dBm") : none;
    const auto peakAt = m_peak >= 0 ? tsa::pointText(m_sweep.hz[m_peak], m_sweep.range).split(kSpace) : QStringList();
    all["peakFrequency"] = fresh && m_peak >= 0 ? pair(peakAt.value(0), peakAt.value(1)) : none;
    all["floor"] = fresh && std::isfinite(m_floor) ? pair(tsa::powerText(m_floor), "dBm") : none;
    return all;
}

QVariantMap Backend::frequencyParts(double hz, const QString &unit) const {
    if (!unit.isEmpty())
        return {{"number", tsa::numberIn(std::llround(hz), unit)}, {"unit", unit}};
    const auto parts = tsa::frequencyParts(hz);
    return {{"number", parts.number}, {"unit", parts.unit}};
}

QString Backend::rangeProblem(const QString &start, const QString &startUnit,
                              const QString &stop, const QString &stopUnit) const {
    const auto a = tsa::parseFrequency(start, startUnit), b = tsa::parseFrequency(stop, stopUnit);
    const QString help = tr("Type a number such as 4.115, with a point for decimals.");
    if (!a)
        return tr("The start is not a frequency.") + ' ' + help;
    if (!b)
        return tr("The stop is not a frequency.") + ' ' + help;
    if (*a >= *b)
        return tr("The start must be below the stop.");
    if (*b - *a < tsa::kMinSpanHz)
        return tr("The start and stop must be at least 1 kHz apart.");
    return {};
}

QString Backend::rangeCaution(const QString &start, const QString &startUnit,
                              const QString &stop, const QString &stopUnit) const {
    const auto a = tsa::parseFrequency(start, startUnit), b = tsa::parseFrequency(stop, stopUnit);
    if (a && b && (*a < tsa::kPrintedMinHz || *b > tsa::kPrintedMaxHz))
        return tr("The tinySA Ultra is made for 100 kHz to 5.3 GHz. Readings outside that are not reliable.");
    return {};
}

bool Backend::applyRange(const QString &start, const QString &startUnit,
                         const QString &stop, const QString &stopUnit) {
    const QString problem = rangeProblem(start, startUnit, stop, stopUnit);
    if (!problem.isEmpty()) {
        say(problem, "error");
        return false;
    }
    if (refusedWhileSaving())
        return false;
    if (!connected()) {
        say(tr("The range was not set: the tinySA is not connected."), "error");
        return false;
    }
    m_analyzer.setRange(*tsa::parseFrequency(start, startUnit), *tsa::parseFrequency(stop, stopUnit));
    say(tr("Setting the range…"), "busy");
    return true;
}

// The range, RBW, and pause belong to the run while there is one.
bool Backend::refusedWhileSaving() {
    if (!m_auto.active())
        return false;
    say(tr("Auto save is using the tinySA. Stop it first to change this."), "notice", 6000);
    return true;
}

void Backend::setRbw(double rbwHz) {
    if (refusedWhileSaving())
        return;
    if (!connected()) {
        say(tr("The RBW was not set: the tinySA is not connected."), "error");
        return;
    }
    m_analyzer.setRbw(rbwHz);
    say(tr("Setting the RBW…"), "busy");
}

void Backend::toggleHold() {
    if (refusedWhileSaving())
        return;
    m_held = !m_held;
    m_analyzer.setHold(m_held);
    emit stateChanged();
}

void Backend::fitAxis() {
    m_axisAuto = true;
    m_axisTooTall = 1000;
    autoAxis();
    emit axisChanged();
}

// Round to whole tens with some air above and below. The axis only moves when
// the trace would leave it, or has been needlessly small for several sweeps,
// so the picture does not jump with every sweep.
void Backend::autoAxis() {
    if (!m_axisAuto || !hasSweep() || m_peak < 0)
        return;
    double low = 1e9;
    for (const double v : m_sweep.dbm)
        if (std::isfinite(v))
            low = std::min(low, v);
    const double high = m_sweep.dbm[m_peak];
    const double bottom = std::floor((low - 4) / 10) * 10;
    const double top = std::max(std::ceil((high + 8) / 10) * 10, bottom + 50);
    const bool leaves = high > m_axisTop - 3 || low < m_axisBottom + 1;
    m_axisTooTall = m_axisTop - m_axisBottom >= top - bottom + 20 || m_axisBottom <= bottom - 20 ? m_axisTooTall + 1 : 0;
    if (!leaves && m_axisTooTall < 5)
        return;
    m_axisTooTall = 0;
    if (top != m_axisTop || bottom != m_axisBottom) {
        m_axisTop = top;
        m_axisBottom = bottom;
        emit axisChanged();
    }
}

QString Backend::setAxis(const QString &top, const QString &bottom) {
    const auto level = [](QString text, bool *ok) {
        text.replace(kMinus, '-');
        return text.simplified().toDouble(ok);
    };
    bool okTop, okBottom;
    const double a = level(top, &okTop), b = level(bottom, &okBottom);
    QString problem;
    if (!okTop || !okBottom || !std::isfinite(a) || !std::isfinite(b))
        problem = tr("The top and bottom of the power axis must be numbers, such as −50.");
    else if (a < b + 1)
        problem = tr("The top of the power axis must be at least 1 dB above the bottom.");
    else if (a > 100 || b < -200)
        problem = tr("The power axis must stay between −200 and 100 dBm.");
    if (!problem.isEmpty()) {
        say(problem, "error");
        return problem;
    }
    m_axisAuto = false;
    m_axisTop = a;
    m_axisBottom = b;
    emit axisChanged();
    return {};
}

void Backend::setPicker(std::unique_ptr<FilePicker> picker) {
    m_picker = std::move(picker);
    connect(m_picker.get(), &FilePicker::chosen, this, &Backend::writeCsv);
    connect(m_picker.get(), &FilePicker::folderChosen, this, &Backend::folderChosen);
    connect(m_picker.get(), &FilePicker::failed, this, [this](const QString &problem) { say(problem, "error"); });
}

// The folder saved to last, else Documents.
QString Backend::saveFolder() const {
    const QString last = QSettings(m_settingsFile, QSettings::IniFormat).value("saveFolder").toString();
    for (const QString &folder : {last, QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation)})
        if (!folder.isEmpty() && QFileInfo(folder).isDir())
            return folder;
    return QDir::homePath();
}

void Backend::saveCsv() {
    if (!canSave()) {
        say(tr("There is no finished sweep to save yet."), "error");
        return;
    }
    if (!m_picker) {
        say(tr("The file dialog is not available on this desktop."), "error");
        return;
    }
    // Sweeps keep coming while the dialog is open. The one to save is the one
    // that was on the screen when Save was pressed.
    m_toSave = m_sweep;
    m_picker->saveCsv(saveFolder() + '/' + tsa::csvName(m_toSave.range, m_toSave.rbwHz, m_toSave.when));
}

void Backend::writeCsv(QString path) {
    // A name typed without an ending gets one, unless that would overwrite a
    // file the dialog did not ask about.
    if (QFileInfo(path).suffix().isEmpty() && !QFileInfo::exists(path + ".csv"))
        path += ".csv";
    const QFileInfo target(path);
    const QByteArray text = tsa::csvText(m_toSave.hz, m_toSave.dbm);
    const QString problem = writeWhole(path, text);
    if (!problem.isEmpty()) {
        say(tr("The file was not saved: %1.").arg(problem), "error");
        return;
    }
    QSettings(m_settingsFile, QSettings::IniFormat).setValue("saveFolder", target.absolutePath());
    say(tr("Saved %n points to %1 in %2", "", int(m_toSave.dbm.size())).arg(target.fileName(), shortPath(target.absolutePath())),
        "good", 15000); // long enough to note the name
    m_auto.refresh(); // the file may be in the folder of the next run
}

void Backend::say(const QString &message, const QString &kind, int ms) {
    m_message = message;
    m_messageKind = kind;
    if (ms == 0 && kind == "good")
        ms = 6000;
    if (ms > 0)
        m_messageTimer.start(ms);
    else
        m_messageTimer.stop();
    emit messageChanged();
}

QString Backend::rbwName(double rbwHz) const {
    return rbwHz < 0 ? QStringLiteral("–") : rbwHz == 0 ? tr("Auto") : tsa::frequencyText(rbwHz);
}

void Backend::chooseFolder(const QString &current) {
    if (!m_picker) {
        say(tr("The file dialog is not available on this desktop."), "error");
        return;
    }
    const QString folder = AutoSave::cleanFolder(current);
    m_picker->chooseFolder(AutoSave::folderProblem(folder).isEmpty() ? folder : saveFolder());
}

QVariantList Backend::rbwOptionsFor(const QVariantMap &form) const {
    const auto frequency = [&](const QString &key) {
        return tsa::parseFrequency(form.value(key).toString(), form.value(key + "Unit").toString());
    };
    const auto a = frequency("start"), b = frequency("stop");
    if (!a || !b || *a >= *b)
        return rbwOptionsIn(m_settings.range);
    tsa::Range range{*a, *b, m_settings.range.points > 1 ? m_settings.range.points : 450};
    // A step near the stop: the steps up there take longest.
    const auto span = frequency("span");
    if (form.value("stepping").toBool() && span && *span > 0)
        range.startHz = std::max(*a, *b - *span);
    return rbwOptionsIn(range);
}

static QString grouped(qint64 number) { return QLocale(QLocale::English).toString(number); }

// What is in the form as a plan, or what is wrong with it and in which box.
QString Backend::readForm(const QVariantMap &form, AutoSavePlan *plan, QString *field) const {
    const auto text = [&](const QString &key) { return form.value(key).toString(); };
    const auto frequency = [&](const QString &key) { return tsa::parseFrequency(text(key), text(key + "Unit")); };
    const auto unit = [&](const QString &key) { return tsa::typedUnit(text(key), text(key + "Unit")); };

    *field = "range";
    QString problem = rangeProblem(text("start"), text("startUnit"), text("stop"), text("stopUnit"));
    if (!problem.isEmpty())
        return problem;
    plan->startHz = *frequency("start");
    plan->stopHz = *frequency("stop");

    const bool stepping = form.value("stepping").toBool();
    if (stepping) {
        *field = "span";
        plan->spanHz = frequency("span").value_or(-1);
        plan->startUnit = unit("start");
        plan->stopUnit = unit("stop");
        plan->spanUnit = unit("span");
        problem = spanProblem(*plan);
        if (!problem.isEmpty())
            return problem;
    }

    *field = "rbw";
    plan->rbwHz = form.value("rbw", -1).toDouble();
    if (plan->rbwHz < 0)
        return tr("Choose an RBW.");

    if (!stepping) {
        *field = "name";
        plan->name = AutoSave::cleanName(text("name"));
        problem = AutoSave::nameProblem(plan->name);
        if (!problem.isEmpty())
            return problem;
    }

    *field = "folder";
    plan->folder = AutoSave::cleanFolder(text("folder"));
    problem = AutoSave::folderProblem(plan->folder);
    if (!problem.isEmpty())
        return problem;

    *field = "count";
    bool number = false;
    plan->count = text("count").trimmed().toInt(&number);
    const bool counts = number && plan->count >= 1 && plan->count <= AutoSave::kMostFiles;
    if (stepping) {
        if (!counts)
            return tr("Type how many files to make of each step, from 1 to 1,000,000.");
        const qint64 all = plan->count * tsa::stepCount(plan->startHz, plan->stopHz, plan->spanHz);
        if (all > AutoSave::kMostFiles)
            return tr("That makes %1 files in all. The most is 1,000,000.").arg(grouped(all));
    } else if (form.value("untilStopped").toBool()) {
        plan->count = 0;
    } else if (!counts) {
        return tr("Type how many files to make, from 1 to 1,000,000.");
    }
    field->clear();
    return {};
}

QString Backend::spanProblem(const AutoSavePlan &plan) const {
    if (plan.spanHz < 0)
        return tr("The span is not a frequency.") + ' ' + tr("Type a number such as 0.25, with a point for decimals.");
    if (plan.spanHz < tsa::kMinSpanHz)
        return tr("The span must be at least 1 kHz.");
    const qint64 width = plan.stopHz - plan.startHz;
    if (plan.spanHz > width)
        return tr("The span is wider than the whole range, which is %1 wide.").arg(tsa::frequencyText(double(width)));
    const qint64 steps = tsa::stepCount(plan.startHz, plan.stopHz, plan.spanHz);
    if (steps > AutoSave::kMostSteps)
        return tr("That span makes %1 steps. The most is %2, so choose a wider one.")
            .arg(grouped(steps), grouped(AutoSave::kMostSteps));
    const qint64 rest = width % plan.spanHz;
    if (rest > 0 && rest < tsa::kMinSpanHz)
        return tr("The last step would be only %1 wide, and a sweep needs at least 1 kHz. Change the span or the stop.")
            .arg(tsa::frequencyText(double(rest)));
    return {};
}

QVariantMap Backend::planAutoSave(const QVariantMap &form, bool connected) const {
    AutoSavePlan plan;
    QString field;
    const QString problem = readForm(form, &plan, &field);
    if (!problem.isEmpty())
        return {{"ok", false}, {"field", field}, {"problem", problem}, {"caution", QString()}, {"text", QString()},
                {"names", QString()}, {"steps", 0}};

    const QVector<AutoSaveStep> steps = AutoSave::stepsOf(plan);
    const AutoSaveStep &first = steps.first(), &last = steps.last();
    const QString firstFile = AutoSave::fileName(first.name, first.next);
    const QString lastFile = AutoSave::fileName(last.name, last.next + std::max(1, plan.count) - 1);
    // Reading a sweep out and starting the next one takes a moment too, and so
    // does setting the next step.
    double each = 0, all = 0;
    int used = 0;
    for (const AutoSaveStep &step : steps) {
        const tsa::Range range{step.startHz, step.stopHz, m_settings.range.points > 1 ? m_settings.range.points : 450};
        each = estimate(range, plan.rbwHz > 0 ? plan.rbwHz : tsa::autoRbwHz(range.spacingHz())) + 0.5;
        all += each * plan.count + (plan.stepping() ? 1.0 : 0.0);
        used += step.next > 1;
    }

    QStringList text;
    if (plan.count == 0)
        text << tr("Saves %1, %2 and so on until you press Stop, one about every %3.")
                    .arg(firstFile, AutoSave::fileName(first.name, first.next + 1), tsa::durationText(each));
    else if (steps.size() > 1)
        text << (plan.count == 1 ? tr("Saves a file for each of %1 steps: %2 to %3. They take about %4.")
                                       .arg(grouped(steps.size()), firstFile, lastFile, tsa::durationText(all))
                                 : tr("Saves %1 files for each of %2 steps, %3 in all: %4 to %5. They take about %6.")
                                       .arg(grouped(plan.count), grouped(steps.size()), grouped(plan.count * steps.size()),
                                            firstFile, lastFile, tsa::durationText(all)));
    else
        text << (plan.count == 1 ? tr("Saves %1. It takes about %2.").arg(firstFile, tsa::durationText(all))
                                 : tr("Saves %1 to %2. They take about %3.").arg(firstFile, lastFile, tsa::durationText(all)));
    if (steps.size() > 1 && last.stopHz - last.startHz < plan.spanHz)
        text << tr("The last step is narrower, %1 to %2.")
                    .arg(tsa::textIn(last.startHz, plan.startUnit), tsa::textIn(last.stopHz, plan.stopUnit));
    if (used > 0)
        text << (steps.size() == 1 ? tr("Files up to %1 are already there and stay as they are.").arg(AutoSave::fileName(first.name, first.next - 1))
                 : used == 1 ? tr("One step already has files there. They stay as they are, and its numbers go on after them.")
                             : tr("%1 steps already have files there. They stay as they are, and the numbers go on after them.").arg(grouped(used)));

    const bool more = plan.count != 1 || steps.size() > 1;
    return {{"ok", connected}, {"field", connected ? "" : "tinySA"},
            {"problem", connected ? QString() : tr("Connect the tinySA to start.")},
            {"caution", rangeCaution(form.value("start").toString(), form.value("startUnit").toString(),
                                     form.value("stop").toString(), form.value("stopUnit").toString())},
            {"text", text.join(' ')}, {"names", more ? firstFile + tr(", …") : firstFile},
            {"steps", plan.stepping() ? int(steps.size()) : 0}, {"first", firstFile}, {"last", lastFile}};
}

bool Backend::startAutoSave(const QVariantMap &form) {
    if (m_auto.active())
        return false;
    const QVariantMap checked = planAutoSave(form, connected());
    if (!checked["ok"].toBool()) {
        say(checked["problem"].toString(), "error");
        return false;
    }
    say({}, {});
    // A run sweeps, so it also ends a pause.
    if (m_held) {
        m_held = false;
        m_analyzer.setHold(false);
    }
    AutoSavePlan plan;
    QString field;
    readForm(form, &plan, &field);
    m_auto.begin(plan);
    return true;
}

QVariantMap Backend::describe(const QString &key, const QVariant &arg) const {
    const auto entry = m_glossary.value(key);
    QString term = entry.first;
    if (key == "rbw.option" && arg.toDouble() > 0)
        term = tr("RBW %1").arg(tsa::frequencyText(arg.toDouble()));
    if (key == "auto.rbw.option" && arg.toMap().value("hz").toDouble() > 0)
        term = tr("RBW %1").arg(tsa::frequencyText(arg.toMap().value("hz").toDouble()));
    return {{"term", term}, {"text", entry.second}, {"now", nowLine(key, arg)}};
}

QString Backend::pointLine(int point) const {
    if (point < 0 || point >= m_sweep.dbm.size())
        return {};
    if (!std::isfinite(m_sweep.dbm[point]))
        return tr("%1: no reading (point %2 of %3)")
            .arg(tsa::pointText(m_sweep.hz[point], m_sweep.range)).arg(point + 1).arg(m_sweep.dbm.size());
    return tr("%1, %2 dBm (point %3 of %4)")
        .arg(tsa::pointText(m_sweep.hz[point], m_sweep.range), tsa::powerText(m_sweep.dbm[point]))
        .arg(point + 1).arg(m_sweep.dbm.size());
}

QString Backend::nowLine(const QString &key, const QVariant &arg) const {
    const tsa::Range range = m_settings.range;
    const bool known = range.points > 0;
    const QVariantMap place = arg.toMap();
    const int point = place.value("point", -1).toInt();

    static const QStringList locked{"start", "stop", "setrange", "rbw", "pause", "auto.start", "auto.stop", "auto.step",
                                    "auto.span", "auto.rbw", "auto.name", "auto.names", "auto.folder", "auto.browse",
                                    "auto.count", "auto.count.each", "auto.forever"};
    if (m_auto.active() && locked.contains(key))
        return tr("Locked while auto save is running.");
    if (key == "status") {
        if (!problem().isEmpty())
            return problem();
        if (m_state == Analyzer::Sweeping && showProgress())
            return tr("Sweeping: about %1% of this sweep is done.").arg(int(progress() * 100));
        return status();
    }
    if (key == "device") {
        return m_firmware.isEmpty() ? tr("No tinySA has been found yet.")
                                    : tr("Hardware %1, firmware %2.").arg(m_hardware, m_firmware);
    }
    if (key == "progress")
        return tr("About %1% of a sweep that takes about %2.").arg(int(progress() * 100)).arg(tsa::durationText(m_expected));
    if (key == "pause")
        return m_held ? tr("The sweep is held. Press to resume.") : tr("The tinySA is running. Press to hold the picture.");
    if (key == "message")
        return m_message.isEmpty() ? m_auto.progressText() : m_message;
    if (key == "auto.run" || key == "auto.button" || key == "auto.stop.button" || key == "auto.progress")
        return m_auto.active() ? m_auto.progressText() : QString();
    if (key == "auto.plan" || key == "auto.problem")
        return arg.toString(); // when it does not fit in the form
    if (key.startsWith("auto.rbw.")) {
        const QString time = arg.toMap().value("time").toString();
        return time.isEmpty() ? QString() : tr("A sweep of this run would take about %1.").arg(time);
    }
    if (key == "auto.span" || key == "auto.names") {
        const int steps = place.value("steps").toInt();
        if (steps == 0)
            return {};
        return key == "auto.span" ? steps == 1 ? tr("One step, as wide as the whole range.") : tr("%1 steps.").arg(grouped(steps))
                                  : tr("From %1 to %2.").arg(place.value("first").toString(), place.value("last").toString());
    }
    if (key == "save") {
        return canSave() ? tr("Saves %n points, %1 to %2 with an RBW of %3, measured at %4.", "", int(m_sweep.dbm.size()))
                               .arg(tsa::frequencyText(m_sweep.range.startHz), tsa::frequencyText(m_sweep.range.stopHz),
                                    tsa::frequencyText(m_sweep.rbwHz), m_sweep.when.toString("HH:mm:ss"))
                         : tr("There is no finished sweep to save yet.");
    }
    if (key == "plot.waiting")
        return waitingFor();
    if (key == "plot.problem")
        return problem();

    if (known) {
        if (key == "start")
            return tr("Now %1.").arg(tsa::frequencyText(range.startHz));
        if (key == "stop")
            return tr("Now %1.").arg(tsa::frequencyText(range.stopHz));
        if (key == "center")
            return tr("Halfway between %1 and %2.").arg(tsa::frequencyText(range.startHz), tsa::frequencyText(range.stopHz));
        if (key == "span")
            return tr("%1 − %2 = %3.").arg(tsa::frequencyText(range.stopHz), tsa::frequencyText(range.startHz),
                                           tsa::frequencyText(range.stopHz - range.startHz));
        if (key == "points")
            return tr("%1 points in every sweep.").arg(range.points);
        if (key == "spacing")
            return tr("%1 ÷ %2 gaps = %3.").arg(tsa::frequencyText(range.stopHz - range.startHz)).arg(range.points - 1).arg(spacingText());
        if (key == "attenuation")
            return m_settings.attenuationDb > 0
                ? tr("The signal is weakened by %1 dB before it is measured.").arg(tsa::powerText(m_settings.attenuationDb, 0))
                : tr("0 dB: the signal is measured as it arrives.");
        if (key == "battery" && m_settings.batteryMv > 0)
            return tr("%1 V now.").arg(m_settings.batteryMv / 1000.0, 0, 'f', 2);
        if (key == "rbw" && m_settings.rbwHz > 0)
            return tr("Now %1%2. Signals closer together than about %1 merge into one bump.")
                .arg(tsa::frequencyText(m_settings.rbwHz), m_rbwAuto ? tr(", chosen by Auto") : QString());
        if (key == "rbw.auto")
            return tr("For this range Auto picks %1. A sweep would take about %2.")
                .arg(tsa::frequencyText(tsa::autoRbwHz(range.spacingHz())),
                     tsa::durationText(estimate(range, tsa::autoRbwHz(range.spacingHz()))));
        if (key == "rbw.option" && arg.toDouble() > 0) {
            const double hz = arg.toDouble();
            const QString time = tsa::durationText(estimate(range, hz));
            return std::abs(hz - m_settings.rbwHz) < 1
                ? tr("In use now. A sweep of this range takes about %1.").arg(time)
                : tr("A sweep of this range would take about %1.").arg(time);
        }
        if (key == "rbw.time" && arg.toDouble() >= 0) {
            const double hz = arg.toDouble() > 0 ? arg.toDouble() : tsa::autoRbwHz(range.spacingHz());
            return tr("About %1 with an RBW of %2.").arg(tsa::durationText(estimate(range, hz)), tsa::frequencyText(hz));
        }
        if (key == "readings" && m_settings.rbwHz > 0) {
            const int n = tsa::readingsPerPoint(range.spacingHz(), m_settings.rbwHz);
            return n > 1 ? tr("%1 readings: the %2 filter is narrow next to the %3 point spacing.")
                               .arg(n).arg(tsa::frequencyText(m_settings.rbwHz), spacingText())
                         : tr("One reading: the %1 filter already covers the %2 point spacing.")
                               .arg(tsa::frequencyText(m_settings.rbwHz), spacingText());
        }
        if (key == "xaxis")
            return tr("From %1 at the left to %2 at the right.").arg(tsa::frequencyText(range.startHz), tsa::frequencyText(range.stopHz));
    }
    if (key == "yaxis")
        return tr("From %1 dBm at the bottom to %2 dBm at the top.").arg(tsa::powerText(m_axisBottom, 0), tsa::powerText(m_axisTop, 0));
    if (key == "axis.auto")
        return m_axisAuto ? tr("On: the axis follows the trace.") : tr("Off: the axis stays where you set it.");
    if (key == "axis.top")
        return tr("Now %1 dBm.").arg(tsa::powerText(m_axisTop, 0));
    if (key == "axis.bottom")
        return tr("Now %1 dBm.").arg(tsa::powerText(m_axisBottom, 0));
    if (key == "grid.power" && place.contains("tickDbm"))
        return tr("This line is at %1 dBm.").arg(tsa::powerText(place.value("tickDbm").toDouble(), 0));
    if (key == "grid.frequency" && place.contains("tickHz"))
        return tr("This line is at %1.").arg(tsa::frequencyText(place.value("tickHz").toDouble()));

    if (hasSweep() && !outdated()) {
        if (key == "sweeptime")
            return tr("The last sweep took %1.").arg(tsa::durationText(m_sweep.seconds));
        if (key == "peak" && m_peak >= 0) {
            const double above = m_sweep.dbm[m_peak] - m_floor;
            const QString where = tr("%1 dBm at %2, %3 dB above the noise floor.")
                .arg(tsa::powerText(m_sweep.dbm[m_peak]), tsa::pointText(m_sweep.hz[m_peak], m_sweep.range)).arg(above, 0, 'f', 1);
            return above < 8 ? where + ' ' + tr("That close to the floor it may only be noise.") : where;
        }
        if (key == "floor")
            return tr("%1 dBm, about %2.").arg(tsa::powerText(m_floor), tsa::wattText(m_floor));
        if (key == "unit.dBm" && std::isfinite(m_floor))
            return tr("The noise floor now, %1 dBm, is about %2.").arg(tsa::powerText(m_floor), tsa::wattText(m_floor));
        if (key == "trace" || key == "plot.above" || key == "plot.below")
            return pointLine(point);
        if (key == "point")
            return pointLine(arg.toInt());
    }
    return {};
}
