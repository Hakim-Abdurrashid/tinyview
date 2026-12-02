// The serial line on Windows and macOS, through Qt Serial Port. It follows
// link.cpp, which Linux keeps: the same waits, and the same three answers.
#include "link.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSerialPort>
#include <QSerialPortInfo>

static const QByteArray kPrompt = "ch> ";

bool Link::open(const QString &path, QString *error) {
    close();
    auto *port = new QSerialPort(path);
    if (!port->open(QIODevice::ReadWrite)) {
        if (error) {
            QString why = port->errorString().trimmed();
            if (why.endsWith('.'))
                why.chop(1);
            // Windows and macOS refuse a port that another program holds.
            *error = port->error() == QSerialPort::PermissionError
                         ? QCoreApplication::translate("Link", "Another program is using the tinySA. Close it to continue.")
                         : QCoreApplication::translate("Link", "The USB port did not open: %1.").arg(why);
        }
        delete port;
        return false;
    }
    // A USB serial port ignores the speed. DTR and RTS go up, as Linux raises
    // them on open: some USB serial devices keep quiet until they see DTR.
    port->setBaudRate(QSerialPort::Baud115200);
    port->setDataTerminalReady(true);
    port->setRequestToSend(true);
    m_port = port;
    m_path = path;
    return true;
}

void Link::close() {
    delete m_port; // which closes it
    m_port = nullptr;
    m_replyDue = false;
}

// Why a wait came back empty: the time ran out, or the port went away.
Link::Result Link::failure() {
    const auto error = m_port->error();
    m_port->clearError();
    if (error != QSerialPort::TimeoutError && error != QSerialPort::NoError)
        return Gone;
    return stillThere() ? Timeout : Gone;
}

// A port whose cable was pulled may report no error at all and only fall
// silent, so after a quiet wait, look for the port itself.
bool Link::stillThere() const {
#ifdef Q_OS_WIN
    for (const QSerialPortInfo &info : QSerialPortInfo::availablePorts())
        if (info.portName().compare(m_port->portName(), Qt::CaseInsensitive) == 0)
            return true;
    return false;
#else
    return QFileInfo::exists(m_path.startsWith('/') ? m_path : "/dev/" + m_path);
#endif
}

Link::Result Link::send(const QByteArray &bytes, int timeoutMs) {
    if (m_port->write(bytes) != bytes.size())
        return Gone;
    QElapsedTimer timer;
    timer.start();
    while (m_port->bytesToWrite() > 0) {
        const int left = timeoutMs - int(timer.elapsed());
        if (left <= 0)
            return Timeout;
        if (!m_port->waitForBytesWritten(left))
            return failure();
    }
    return Ok;
}

Link::Result Link::receive(QByteArray *buffer, int timeoutMs) {
    // What has already arrived is not announced again.
    if (m_port->bytesAvailable() == 0 && !m_port->waitForReadyRead(qMax(timeoutMs, 0)))
        return failure();
    buffer->append(m_port->readAll());
    return m_port->error() == QSerialPort::NoError ? Ok : failure();
}

Link::Result Link::drain(int quietMs) {
    while (true) {
        QByteArray thrownAway;
        const Result result = receive(&thrownAway, quietMs);
        if (result != Ok)
            return result == Timeout ? Ok : Gone;
    }
}

Link::Result Link::readUntilPrompt(QByteArray *buffer, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (true) {
        const int left = timeoutMs - int(timer.elapsed());
        if (left <= 0)
            return Timeout;
        const Result result = receive(buffer, left);
        if (result == Gone)
            return Gone;
        if (result == Ok && buffer->endsWith(kPrompt))
            return Ok;
    }
}

Link::Result Link::sync(int timeoutMs) {
    if (!isOpen())
        return Gone;
    if (drain(150) == Gone)
        return Gone;
    // Half a command may be waiting at the prompt; an empty line clears it.
    const Result sent = send("\r", timeoutMs);
    if (sent != Ok)
        return sent;
    QByteArray buffer;
    const Result result = readUntilPrompt(&buffer, timeoutMs);
    if (result == Gone)
        return Gone;
    m_replyDue = result == Timeout;
    if (drain(100) == Gone)
        return Gone;
    return result;
}

Link::Result Link::command(const QByteArray &text, QByteArray *reply, int timeoutMs) {
    if (!isOpen())
        return Gone;
    // While a keypad is open on its screen the tinySA holds its answer back.
    // Sending more would only queue up, so wait for the late one first.
    if (m_replyDue) {
        QByteArray late;
        const Result result = readUntilPrompt(&late, timeoutMs);
        if (result != Ok)
            return result;
        m_replyDue = false;
    }
    const Result sent = send(text + '\r', timeoutMs);
    if (sent != Ok)
        return sent;
    QByteArray buffer;
    const Result result = readUntilPrompt(&buffer, timeoutMs);
    if (result != Ok) {
        m_replyDue = result == Timeout;
        return result;
    }
    if (reply) {
        buffer.chop(kPrompt.size());
        buffer.replace("\r", "");
        if (buffer.startsWith(text + '\n')) // the tinySA repeats what it was sent
            buffer.remove(0, text.size() + 1);
        *reply = buffer;
    }
    return Ok;
}
