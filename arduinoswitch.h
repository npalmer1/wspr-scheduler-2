#pragma once
// TCP client for the WiFi Arduino antenna switch / filter board - port of Arduino.cs (ArduinoComms).
// Protocol (port 5000 by default), one command per connection, reply is one line:
//   "set-pin <n> high|low\n"  ->  "Pin: <n> set: high|low"
//   "filter:<freq>\n"         ->  board specific ("error" if not understood)
//
// Differences from the C# version:
//  - failures are reported. C# set ok = (response != "error" || response != ""), which is always true,
//    so a switch that did not answer ("Switching error") was treated as switched and the TX went ahead
//    on whatever antenna was selected before;
//  - a set-pin reply must confirm the pin and level that were asked for;
//  - connect and reply have timeouts (C# could block on Stream.Read);
//  - the reply is read to the end of the line.
// Note: the sketch in Arduino.cs reads only one digit of the pin number, so pins 10-13 select pins 1
// (see tools/arduino_switch_fixed.ino for a corrected sketch).
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

class QObject;

namespace ArduinoSwitch {

struct Result
{
    bool ok = false;
    QString reply;    // what the board answered (trimmed), or empty
    QString error;    // why it failed
};

// C#: ArduinoComms(ip, port, pin, high, "switch", "")  - channel n uses pin n-1 (Form1.Arduino_Comms_1)
Result setPin(const QString &ip, int port, int pin, bool high, int timeoutMs = 3000);
// C#: ArduinoComms(ip, port, 0, high, "filter", freq)
Result setFilter(const QString &ip, int port, const QString &freq, int timeoutMs = 3000);

// One command on a fresh connection, reply up to the first newline (or the board closing the connection)
Result exchange(const QString &ip, int port, const QString &command, int timeoutMs = 3000);

// A board that answered "STATUS" (the AT-14 R4 sketch V8 and later): its lines "mac: ..." and
// "hostname: ..." (V7 has no mac line)
struct Board
{
    QString ip;
    QString mac;        // upper case, "AA:BB:CC:DD:EE:FF", or empty
    QString hostname;
};

// Sends "STATUS" to each address (port, ~48 at a time, timeoutMs each) without blocking, then calls
// done with every board that answered with a mac or hostname line. owner: the sockets' parent - the
// search stops quietly if it is deleted.
void findBoards(QObject *owner, const QStringList &ips, int port, int timeoutMs,
                std::function<void(const QVector<Board> &)> done);

// a.b.c.1 .. a.b.c.254 for the /24 network of ip (empty if ip isn't IPv4)
QStringList subnet24(const QString &ip);

// One command, without blocking: done gets whether it connected, how long that took, and everything
// the board sent back before it closed the connection (or timeoutMs ran out). For the Test button.
struct Query
{
    bool connected = false;
    int connectMs = 0;
    QString reply;     // all lines, as received
    QString error;     // why it couldn't connect, if it couldn't
};
void query(QObject *owner, const QString &ip, int port, const QString &command, int timeoutMs,
           std::function<void(const Query &)> done);

// QSettings key for the MAC of WiFi switch sw (learnt from STATUS, sketch V8+)
inline QString macSettingsKey(int sw) { return QString("switchMac/%1").arg(sw); }

} // namespace ArduinoSwitch
