#pragma once

#include <QByteArray>
#include <QString>

#ifdef TINYVIEW_QSERIALPORT
class QSerialPort;
#endif

// The USB serial line to the tinySA: one text command out, one reply back, up
// to its "ch> " prompt. It is used from one thread only.
//
// Linux has its own code for it (link.cpp). Windows and macOS go through Qt
// Serial Port (seriallink.cpp), which answers the same way.
class Link {
public:
    enum Result { Ok, Timeout, Gone };

    ~Link() { close(); }

    bool open(const QString &path, QString *error);
    void close();
#ifdef TINYVIEW_QSERIALPORT
    bool isOpen() const { return m_port != nullptr; }
#else
    bool isOpen() const { return m_fd >= 0; }
#endif

    // Clears whatever is on the line and waits for a prompt.
    Result sync(int timeoutMs);
    Result command(const QByteArray &text, QByteArray *reply = nullptr, int timeoutMs = 3000);

private:
    Result readUntilPrompt(QByteArray *buffer, int timeoutMs);
    Result send(const QByteArray &bytes, int timeoutMs);

#ifdef TINYVIEW_QSERIALPORT
    // Waits up to timeoutMs for bytes and adds them to the buffer.
    Result receive(QByteArray *buffer, int timeoutMs);
    // Reads until the line has been quiet for quietMs.
    Result drain(int quietMs);
    Result failure();
    bool stillThere() const;

    QSerialPort *m_port = nullptr;
    QString m_path;
#else
    int m_fd = -1;
#endif
    bool m_replyDue = false; // a reply was not waited for and is still on its way
};
