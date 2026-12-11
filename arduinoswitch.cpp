#include "arduinoswitch.h"

#include <QElapsedTimer>
#include <QHostAddress>
#include <QPointer>
#include <QTimer>
#include <memory>
#include <QRegularExpression>
#include <QTcpSocket>

namespace ArduinoSwitch {

Result exchange(const QString &ip, int port, const QString &command, int timeoutMs)
{
    Result r;
    if (ip.trimmed().isEmpty() || port <= 0 || port > 65535) {
        r.error = "Invalid IP or port";
        return r;
    }
    QTcpSocket s;
    s.connectToHost(ip.trimmed(), quint16(port));
    if (!s.waitForConnected(timeoutMs)) {
        r.error = QString("Cannot connect to switch at %1:%2 (%3)").arg(ip).arg(port).arg(s.errorString());
        return r;
    }
    const QByteArray out = command.toLatin1() + '\n';
    s.write(out);
    if (!s.waitForBytesWritten(timeoutMs)) {
        r.error = "Could not send to switch: " + s.errorString();
        return r;
    }
    QByteArray in;
    QElapsedTimer t;
    t.start();
    while (!in.contains('\n')) {
        const int left = timeoutMs - int(t.elapsed());
        if (left <= 0)
            break;
        if (!s.waitForReadyRead(left)) {
            in += s.readAll();
            break;   // timeout, or the board closed the connection
        }
        in += s.readAll();
    }
    r.reply = QString::fromLatin1(in).section('\n', 0, 0).trimmed();
    if (r.reply.isEmpty()) {
        r.error = QString("No reply from switch at %1:%2 to \"%3\"").arg(ip).arg(port).arg(command);
        return r;
    }
    r.ok = true;
    return r;
}

Result setPin(const QString &ip, int port, int pin, bool high, int timeoutMs)
{
    if (pin < 0 || pin > 13) {
        Result r;
        r.error = QString("Pin %1 out of range 0-13").arg(pin);
        return r;
    }
    const QString level = high ? "high" : "low";
    Result r = exchange(ip, port, QString("set-pin %1 %2").arg(pin).arg(level), timeoutMs);
    if (!r.ok)
        return r;
    // The sketch answers "Pin: <n> set: <level>"; anything else (e.g. "error") is a failure.
    static const QRegularExpression re(QStringLiteral("^Pin:\\s*(\\d+)\\s+set:\\s*(high|low)$"),
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(r.reply);
    if (!m.hasMatch()) {
        r.ok = false;
        r.error = QString("Switch did not confirm set-pin %1 %2 (reply \"%3\")").arg(pin).arg(level, r.reply);
    } else if (m.captured(1).toInt() != pin || m.captured(2).toLower() != level) {
        r.ok = false;
        r.error = QString("Switch set pin %1 %2 instead of pin %3 %4 - the sketch only reads one digit; "
                          "update it for pins 10-13")
                      .arg(m.captured(1), m.captured(2)).arg(pin).arg(level);
    }
    return r;
}

Result setFilter(const QString &ip, int port, const QString &freq, int timeoutMs)
{
    Result r = exchange(ip, port, "filter:" + freq.trimmed(), timeoutMs);
    if (r.ok && r.reply.compare("error", Qt::CaseInsensitive) == 0) {
        r.ok = false;
        r.error = QString("Filter board did not accept \"filter:%1\"").arg(freq.trimmed());
    }
    return r;
}

// ---- finding a board that has moved to another address ------------------------------------

namespace {

struct Scan
{
    QStringList queue;
    QVector<Board> found;
    int running = 0;
    int port = 5000;
    int timeoutMs = 1500;
    QPointer<QObject> owner;
    std::function<void(const QVector<Board> &)> done;
};

void startNext(const std::shared_ptr<Scan> &s);

void probeOne(const std::shared_ptr<Scan> &s, const QString &ip)
{
    auto *sock = new QTcpSocket(s->owner);
    auto buf = std::make_shared<QByteArray>();
    auto over = std::make_shared<bool>(false);
    auto finish = [s, sock, buf, over, ip]() {
        if (*over)
            return;
        *over = true;
        buf->append(sock->readAll());
        Board b;
        b.ip = ip;
        for (const QByteArray &raw : buf->split('\n')) {
            const QString l = QString::fromUtf8(raw).trimmed();
            if (l.startsWith("mac:", Qt::CaseInsensitive))
                b.mac = l.mid(4).trimmed().toUpper();
            else if (l.startsWith("hostname:", Qt::CaseInsensitive))
                b.hostname = l.mid(9).trimmed();
        }
        if (!b.mac.isEmpty() || !b.hostname.isEmpty())
            s->found << b;
        sock->abort();
        sock->deleteLater();
        --s->running;
        startNext(s);
    };
    QObject::connect(sock, &QTcpSocket::connected, sock, [sock] { sock->write("STATUS\n"); });
    QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf] { buf->append(sock->readAll()); });
    QObject::connect(sock, &QTcpSocket::disconnected, sock, finish);
    QObject::connect(sock, &QTcpSocket::errorOccurred, sock, [finish](QAbstractSocket::SocketError) { finish(); });
    QTimer::singleShot(s->timeoutMs, sock, finish);
    ++s->running;
    sock->connectToHost(ip, quint16(s->port));
}

void startNext(const std::shared_ptr<Scan> &s)
{
    if (!s->owner)
        return;
    while (s->running < 48 && !s->queue.isEmpty())
        probeOne(s, s->queue.takeFirst());
    if (s->running == 0 && s->queue.isEmpty() && s->done) {
        auto done = std::move(s->done);
        s->done = nullptr;
        done(s->found);
    }
}

} // namespace

void findBoards(QObject *owner, const QStringList &ips, int port, int timeoutMs,
                std::function<void(const QVector<Board> &)> done)
{
    auto s = std::make_shared<Scan>();
    s->queue = ips;
    s->port = port;
    s->timeoutMs = timeoutMs;
    s->owner = owner;
    s->done = std::move(done);
    startNext(s);
}

QStringList subnet24(const QString &ip)
{
    QStringList out;
    QHostAddress a;
    if (!a.setAddress(ip.trimmed()) || a.protocol() != QAbstractSocket::IPv4Protocol)
        return out;
    const quint32 net = a.toIPv4Address() & 0xFFFFFF00u;
    for (quint32 h = 1; h <= 254; ++h)
        out << QHostAddress(net | h).toString();
    return out;
}

void query(QObject *owner, const QString &ip, int port, const QString &command, int timeoutMs,
           std::function<void(const Query &)> done)
{
    auto *sock = new QTcpSocket(owner);
    auto q = std::make_shared<Query>();
    auto over = std::make_shared<bool>(false);
    auto timer = std::make_shared<QElapsedTimer>();
    timer->start();
    auto finish = [sock, q, over, done]() {
        if (*over)
            return;
        *over = true;
        q->reply += QString::fromUtf8(sock->readAll());
        sock->abort();
        sock->deleteLater();
        done(*q);
    };
    QObject::connect(sock, &QTcpSocket::connected, sock, [sock, q, timer, command, finish] {
        q->connected = true;
        q->connectMs = int(timer->elapsed());
        if (command.isEmpty())
            finish();   // connection test only: nothing is sent
        else
            sock->write(command.toLatin1() + '\n');
    });
    QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, q] { q->reply += QString::fromUtf8(sock->readAll()); });
    QObject::connect(sock, &QTcpSocket::disconnected, sock, finish);
    QObject::connect(sock, &QTcpSocket::errorOccurred, sock, [sock, q, finish](QAbstractSocket::SocketError e) {
        if (!q->connected && e != QAbstractSocket::RemoteHostClosedError)
            q->error = sock->errorString();
        finish();
    });
    QTimer::singleShot(timeoutMs, sock, [q, finish] {
        if (!q->connected)
            q->error = "no answer (timed out)";
        finish();
    });
    sock->connectToHost(ip, quint16(port));
}

} // namespace ArduinoSwitch
