#include "link.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static const QByteArray kPrompt = "ch> ";

bool Link::open(const QString &path, QString *error) {
    close();
    m_fd = ::open(path.toLocal8Bit().constData(), O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (m_fd < 0) {
        if (error)
            *error = errno == EBUSY ? QCoreApplication::translate("Link", "Another program is using the tinySA. Close it to continue.")
                   : errno == EACCES ? QCoreApplication::translate("Link", "This account may not open the tinySA's USB port. "
                                                                          "Add it to the dialout group (uucp on Arch), then log out and back in.")
                   : QCoreApplication::translate("Link", "The USB port did not open: %1.").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }
    // Two programs talking at once would mix up each other's replies, so hold
    // the port, and leave if someone else already does.
    if (::flock(m_fd, LOCK_EX | LOCK_NB) != 0) {
        if (error)
            *error = QCoreApplication::translate("Link", "Another program is using the tinySA. Close it to continue.");
        close();
        return false;
    }
    ::ioctl(m_fd, TIOCEXCL);

    termios settings{};
    if (::tcgetattr(m_fd, &settings) == 0) {
        ::cfmakeraw(&settings);
        settings.c_cflag |= CLOCAL | CREAD;
        settings.c_cc[VMIN] = 0;
        settings.c_cc[VTIME] = 0;
        ::tcsetattr(m_fd, TCSANOW, &settings);
    }
    return true;
}

void Link::close() {
    if (m_fd >= 0) {
        ::ioctl(m_fd, TIOCNXCL);
        ::close(m_fd);
    }
    m_fd = -1;
    m_replyDue = false;
}

Link::Result Link::send(const QByteArray &bytes, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    qsizetype done = 0;
    while (done < bytes.size()) {
        const ssize_t n = ::write(m_fd, bytes.constData() + done, size_t(bytes.size() - done));
        if (n > 0) {
            done += n;
            continue;
        }
        if (n < 0 && errno != EAGAIN && errno != EINTR)
            return Gone;
        const int left = timeoutMs - int(timer.elapsed());
        if (left <= 0)
            return Timeout;
        pollfd p{m_fd, POLLOUT, 0};
        ::poll(&p, 1, left);
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL))
            return Gone;
    }
    return Ok;
}

Link::Result Link::readUntilPrompt(QByteArray *buffer, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    char chunk[4096];
    while (true) {
        const int left = timeoutMs - int(timer.elapsed());
        if (left <= 0)
            return Timeout;
        pollfd p{m_fd, POLLIN, 0};
        const int ready = ::poll(&p, 1, left);
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready > 0 && (p.revents & POLLIN)) {
            const ssize_t n = ::read(m_fd, chunk, sizeof chunk);
            if (n > 0) {
                buffer->append(chunk, n);
                if (buffer->endsWith(kPrompt))
                    return Ok;
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EINTR))
                continue;
            return Gone; // the cable was pulled or the tinySA switched off
        }
        if (ready > 0)
            return Gone;
    }
}

Link::Result Link::sync(int timeoutMs) {
    if (!isOpen())
        return Gone;
    char chunk[4096];
    pollfd p{m_fd, POLLIN, 0};
    while (::poll(&p, 1, 150) > 0) {
        if (!(p.revents & POLLIN))
            return Gone;
        const ssize_t n = ::read(m_fd, chunk, sizeof chunk);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR))
            return Gone;
    }
    // Half a command may be waiting at the prompt; an empty line clears it.
    const Result sent = send("\r", timeoutMs);
    if (sent != Ok)
        return sent;
    QByteArray buffer;
    const Result result = readUntilPrompt(&buffer, timeoutMs);
    if (result == Gone)
        return Gone;
    m_replyDue = result == Timeout;
    while (::poll(&p, 1, 100) > 0) {
        if (!(p.revents & POLLIN) || ::read(m_fd, chunk, sizeof chunk) <= 0)
            return Gone;
    }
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
