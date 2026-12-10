// Form1's side of the receive window: set-up at load (C#: Read_Audio + rxForm.set_header),
// the clock / start-of-cycle calls from daytimer_Action, and the "stop RX" checkbox.
// and the RX & Sound tab (device lists, gain slider and level meter, wsprd folder, Save_Audio).
#include "mainwindow.h"
#include <QStandardPaths>
#include <QStatusBar>
#include "ui_mainwindow.h"

#include "msg.h"
#include "rxform.h"
#include "rxspot.h"
#include "txplan.h"
#include "wspraudioin.h"
#include "wspraudioout.h"

#include <QDir>
#include <QFileInfo>
#include <QListWidget>
#include <QSignalBlocker>
#include <QFileDialog>
#include <QRegularExpression>

#include "version.h"

#include <cmath>

QString MainWindow::rxCallsign() const
{
    // C#: C = baseCalltextBox.Text; if (Type2checkBox.Checked) C = CalltextBox.Text
    return (ui->Type2checkBox->isChecked() ? ui->CalltextBox->text() : ui->baseCalltextBox->text()).trimmed();
}

void MainWindow::setupReceiver()
{
    if (!m_rx)
        m_rx = new RxForm(nullptr);   // own top-level window, like the C# form
    const DbSettings db = m_store.settings();
    m_rx->store().setSettings(db);

    // C#: Read_Audio
    if (const auto rs = m_rx->store().readRxSettings()) {
        m_audioInName = rs->inputName;
        m_audioOutName = rs->outputName;
        m_inLevel = qBound(1, rs->inLevel, 500);
        m_outLevel = rs->outLevel;
        m_gain = m_inLevel / 100.0f;
        m_wsprdPath = rs->wsprdPath.trimmed();
        const QSignalBlocker b(ui->samecheckBox);
        ui->samecheckBox->setChecked(rs->sameDevice);
    }
#ifndef Q_OS_WIN
    // a Windows path from a database copied from Windows means nothing here
    if (QRegularExpression("^[A-Za-z]:[\\\\/]").match(m_wsprdPath).hasMatch())
        m_wsprdPath.clear();
    if (m_wsprdPath.isEmpty()) {   // wherever wsprd is: /usr/local/bin (install.sh), /usr/bin (WSJT-X) ...
        const QString found = QStandardPaths::findExecutable("wsprd");
        if (!found.isEmpty())
            m_wsprdPath = QFileInfo(found).absolutePath();
    }
#endif
    if (m_wsprdPath.isEmpty())
        m_wsprdPath = Rx::defaultDataDir();   // C#: root + "WSPR_Sked"
    ui->wsprdtextBox->setText(QDir::toNativeSeparators(m_wsprdPath));

    // C#: MonitorMic set the slider up: 1..500 = gain 0.01..5
    // Signals blocked for setRange too: it moves the slider from 0 to 1, and the handler then
    // overwrote the saved level with 1 (gain 0.01) before setValue below could apply it.
    {
        const QSignalBlocker b(ui->trackBarGain);
        ui->trackBarGain->setRange(1, 500);
        ui->trackBarGain->setTickInterval(50);
        ui->trackBarGain->setValue(m_inLevel);
    }
    ui->gainlabel->setText(QString::number(m_gain));
    ui->gainlabel->adjustSize();
    ui->volumeMeter1->setRange(0, 1000);
    findSound();
    matchAudioList();

    m_rx->setGain(m_gain);
    m_rx->setHeader(rxCallsign(), db, ui->LocatortextBox->text(), m_audioInName, m_wsprdPath, WSPRSKED_VERSION);
    m_rxGroupTitle = ui->RXAudiogroupBox->title();
    // the frequency the slider applies to: a QLabel named rxFreqlabel placed in Designer is used if
    // there is one, otherwise one is put above "Fine tune mic/line level"
    m_rxFreqLabel = ui->RXAudiogroupBox->findChild<QLabel *>("rxFreqlabel");
    if (!m_rxFreqLabel) {
        m_rxFreqLabel = new QLabel(ui->RXAudiogroupBox);
        m_rxFreqLabel->setObjectName("rxFreqlabel");
        m_rxFreqLabel->move(ui->label102->x(), qMax(18, ui->label102->y() - 24));
        QFont f = ui->label102->font();
        f.setBold(true);
        m_rxFreqLabel->setFont(f);
        m_rxFreqLabel->show();
    }
    // dial frequency: from rigctld when it answers (getRigF), else the default frequency
    setRxFrequency(m_dialMHz.isEmpty() ? QString::number(m_cfg.defaultF, 'f', 6) : m_dialMHz);

    // C#: Form1_Load called MonitorMic, so the level bar was live from the start (Monitor mic/line
    // restarts it, Stop stops it)
    startLevelMonitor(false);
}

// The C# meter was NAudio's VolumeMeter with MinDb -60 and MaxDb 18: the bar shows the level in dB, so
// it moves steadily rather than with every peak. Full scale (0 dB) is 60/78 of the way up, as there.
int MainWindow::meterPosition(float amplitude)
{
    constexpr double minDb = -60.0, maxDb = 18.0;
    const double db = amplitude > 0.0f ? 20.0 * std::log10(double(amplitude)) : minDb;
    return int(1000.0 * (qBound(minDb, db, maxDb) - minDb) / (maxDb - minDb));
}

void MainWindow::startLevelMonitor(bool announce)
{
    if (!m_levelMon) {
        m_levelMon = new InputLevelMonitor(this);
        connect(m_levelMon, &InputLevelMonitor::level, this,
                [this](float peak) { ui->volumeMeter1->setValue(meterPosition(peak)); });
    }
    m_levelMon->setGain(m_gain);
    if (!m_levelMon->start(m_audioInName)) {
        if (announce)
            Msg::timed(this, m_levelMon->lastError(), "RX audio", 2500);
        else
            statusBar()->showMessage("Input level: " + m_levelMon->lastError(), 10000);
    }
}

void MainWindow::showReceiver()
{
    if (m_rx && !m_stopRX)
        m_rx->show();
}

void MainWindow::receiverTick(const QDateTime &utc)
{
    if (!m_rx)
        return;
    // Always UTC: C# used local time here when "LT" was ticked, which shows local time as "UTC" and
    // would start cycles at the wrong moment in a time zone with an odd number of minutes' offset
    m_rx->setTime(utc.toString("HH:mm:ss"), QDateTime::currentDateTime().toString("HH:mm"));

    const int m = utc.time().minute(), s = utc.time().second();
    const bool startWindow = (m % 2 == 1 && s == 59) || (m % 2 == 0 && s <= 1);
    if (startWindow && !m_recordFlag) {
        m_recordFlag = true;
        if (txSlotActiveNow())
            m_rx->setLabel("idle/not receiving");
        else if (!m_stopRX)
            m_rx->startReceive();
    }
    if (m % 2 == 0 && s >= 7 && s <= 9)
        m_recordFlag = false;   // C#: allows for missed timer ticks
}

// ---- RX & Sound tab ---------------------------------------------------------------------------

namespace {
// "1: Microphone (USB Audio Device)" -> "Microphone (USB Audio Device)" (C# list text had the WinMM index)
QString bareName(QString n)
{
    n.remove(QRegularExpression("^\\d+:\\s*"));
    return n.trimmed();
}

// Find a saved name in a list: exact, then without the C# index, then a name Windows cut to 31 characters
int findName(const QListWidget *list, const QString &saved)
{
    const QString want = bareName(saved);
    if (want.isEmpty())
        return -1;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->text().compare(want, Qt::CaseInsensitive) == 0)
            return i;
    if (want.size() >= 8)
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text().startsWith(want, Qt::CaseInsensitive))
                return i;
    return -1;
}

// "(USB Audio Device)" part of a Windows device name: the same for a card's input and output
QString cardPart(const QString &n)
{
    const int open = n.indexOf('(');
    return open >= 0 ? n.mid(open).trimmed() : n.trimmed();
}
} // namespace

// C#: findSound. Lists come from Qt Multimedia (Windows device names, no WinMM index numbers).
void MainWindow::findSound()
{
    const QSignalBlocker b1(ui->audioOutlistBox), b2(ui->audioInlistBox);
    ui->audioOutlistBox->clear();
    ui->audioInlistBox->clear();
    ui->audioOutlistBox->addItems(WsprAudioOut::outputDeviceNames());
    ui->audioInlistBox->addItems(WsprAudioIn::inputDeviceNames());
#ifndef Q_OS_WIN
    // Qt gets the devices from the sound server (PulseAudio, or PipeWire's pulse layer): none at all
    // usually means it isn't running, or the card's profile is "off" - say so instead of empty lists
    if (ui->audioOutlistBox->count() == 0 && ui->audioInlistBox->count() == 0) {
        const QString tip = "Qt lists the sound devices that PulseAudio / PipeWire offers. Check in a terminal:\n"
                            "  pactl info            (is the sound server running?)\n"
                            "  pactl list short cards / sinks / sources\n"
                            "If pactl isn't there:  sudo apt install pipewire-pulse pulseaudio-utils\n"
                            "If the card's profile is off: Settings > Sound, or plug in the rig's USB sound interface.";
        for (QListWidget *l : {ui->audioOutlistBox, ui->audioInlistBox}) {
            auto *item = new QListWidgetItem("No sound devices found - hover here", l);
            item->setFlags(Qt::NoItemFlags);   // not a device: can't be chosen
            item->setToolTip(tip);
        }
        statusBar()->showMessage("No sound devices found: is PulseAudio / PipeWire running? (pactl info)", 15000);
    }
#endif
}

// C#: match_audio_list
void MainWindow::matchAudioList()
{
    const QSignalBlocker b1(ui->audioOutlistBox), b2(ui->audioInlistBox);
    const int o = findName(ui->audioOutlistBox, m_audioOutName);
    ui->audioOutlistBox->setCurrentRow(o);
    ui->AudioOutlabel->setText(o >= 0 ? ui->audioOutlistBox->item(o)->text() : "No output device");
    const int i = findName(ui->audioInlistBox, m_audioInName);
    ui->audioInlistBox->setCurrentRow(i);
    // C# showed the output name here (typo); this shows the input
    ui->AudioInlabel->setText(i >= 0 ? ui->audioInlistBox->item(i)->text() : "No input device");
    ui->AudioOutlabel->adjustSize();
    ui->AudioInlabel->adjustSize();
}

void MainWindow::audioUpdatebutton_Click()
{
    findSound();
    matchAudioList();
}

void MainWindow::audioOutlistBox_SelectedIndexChanged(int row)
{
    if (row < 0)
        return;
    m_audioOutName = ui->audioOutlistBox->item(row)->text();
    ui->AudioOutlabel->setText(m_audioOutName);
    ui->AudioOutlabel->adjustSize();
    if (ui->samecheckBox->isChecked())
        selectSameCard();
}

void MainWindow::audioInlistBox_SelectedIndexChanged(int row)
{
    if (row < 0)
        return;
    m_audioInName = ui->audioInlistBox->item(row)->text();
    ui->AudioInlabel->setText(m_audioInName);
    ui->AudioInlabel->adjustSize();
    if (m_levelMon && m_levelMon->isRunning())
        m_levelMon->start(m_audioInName);   // follow the new choice
}

// C# listed the output devices as inputs when ticked (one WinMM index for both directions).
// Qt keeps inputs and outputs separate, so this picks the input on the same card as the output.
void MainWindow::selectSameCard()
{
    const QString card = cardPart(m_audioOutName);
    if (card.isEmpty())
        return;
    for (int i = 0; i < ui->audioInlistBox->count(); ++i)
        if (cardPart(ui->audioInlistBox->item(i)->text()).compare(card, Qt::CaseInsensitive) == 0) {
            ui->audioInlistBox->setCurrentRow(i);
            return;
        }
}

void MainWindow::samecheckBox_CheckedChanged(bool checked)
{
    if (checked)
        selectSameCard();
}

void MainWindow::trackBarGain_ValueChanged(int value)
{
    value = qMax(1, value);
    if (m_rxEditRow >= 0) {
        // setting one band's level: try it on the level bar, and on the receiver if it is on that band
        const float g = value / 100.0f;
        if (m_levelMon)
            m_levelMon->setGain(g);
        if (m_rx && rxBandRow(m_dialMHz.toDouble()) == m_rxEditRow)
            m_rx->setGain(g);
        showGainLabel();
        return;
    }
    m_inLevel = value;   // the main level (saved with Save Audio Devices)
    applyRxLevel();      // applies to the recording in progress too, unless this band has its own level
}

// ---- per-band RX audio level --------------------------------------------------------------
// The slider is normally the main RX level, used on every band without a level of its own.
// Edit (or double-click) on the frequency list sets a level for one band; Save stores it in
// wspr.frequencies.RXAudioLevel. The level follows the receiver's frequency: it changes when a slot
// retunes the rig (odd :55, between recordings) and whenever the dial frequency is read.

void MainWindow::setRxFrequency(const QString &mhz)
{
    if (m_rx)
        m_rx->setFrequency(mhz);
    m_bandInLevel = rxLevelFor(mhz.toDouble());
    applyRxLevel();
}

void MainWindow::applyRxLevel()
{
    if (m_rxEditRow >= 0)
        return;   // the slider is setting a band's level just now
    m_gain = (m_bandInLevel > 0 ? m_bandInLevel : m_inLevel) / 100.0f;
    if (m_rx)
        m_rx->setGain(m_gain);
    if (m_levelMon)
        m_levelMon->setGain(m_gain);
    showGainLabel();
}

// Beside the slider: the band being set (Edit), else the one selected in the list, else the band
// being received - with whether that band has its own level or uses the main one
void MainWindow::showRxFreqLabel()
{
    if (!m_rxFreqLabel)
        return;
    QString t;
    const int sel = ui->FreqlistBox2->currentRow();
    auto mhz = [](double f) { return QString::number(f, 'g', 10) + " MHz"; };
    auto own = [this](int row) {
        const int l = m_freqLevels[row].rxLevel;
        return l > 0 ? QString("level %1").arg(l / 100.0) : QString("main level");
    };
    if (m_rxEditRow >= 0 && m_rxEditRow < m_freqLevels.size()) {
        t = "Setting " + mhz(m_freqLevels[m_rxEditRow].mhz);
    } else if (sel >= 0 && sel < m_freqLevels.size()) {
        t = "Selected " + mhz(m_freqLevels[sel].mhz) + " (" + own(sel) + ")";
    } else {
        const double rx = m_dialMHz.toDouble();
        const int row = rxBandRow(rx);
        t = rx > 0.0 ? "Receiving " + mhz(row >= 0 ? m_freqLevels[row].mhz : rx)
                           + (row >= 0 ? " (" + own(row) + ")" : QString())
                     : QString("Main level");
    }
    m_rxFreqLabel->setText(t);
    m_rxFreqLabel->adjustSize();
}

void MainWindow::showGainLabel()
{
    QString t;
    if (m_rxEditRow >= 0)
        t = QString("%1 (main %2)").arg(ui->trackBarGain->value() / 100.0).arg(m_inLevel / 100.0);
    else if (m_bandInLevel > 0)
        t = QString("%1 (this band %2)").arg(m_inLevel / 100.0).arg(m_bandInLevel / 100.0);
    else
        t = QString::number(m_inLevel / 100.0);
    ui->gainlabel->setText(t);
    ui->gainlabel->adjustSize();
    showRxFreqLabel();
}

// C#: EditRXbutton (it was never finished there); also a double-click on the list
void MainWindow::EditRXbutton_Click()
{
    const int row = ui->FreqlistBox2->currentRow();
    if (row < 0 || row >= m_freqLevels.size()) {
        Msg::ok(this, "No frequency selected", "RX audio");
        return;
    }
    if (m_transmitting) {
        Msg::timed(this, "Transmitting - try again when the transmission has finished", "RX audio", 3000);
        return;
    }
    const FrequencyLevel &f = m_freqLevels[row];
    m_rxEditRow = row;   // set first, so tuning doesn't put the band's saved level back on the slider

    // pause the schedule while adjusting, so a slot doesn't retune the rig (or transmit) meanwhile;
    // it is switched back on by Save or Cancel - unless it was already off
    m_rxPausedSked = !ui->noSkedcheckBox->isChecked();
    if (m_rxPausedSked) {
        ui->noSkedcheckBox->setChecked(true);   // clears a slot already read for the next cycle
        ui->skedstoplabel->setText("Sked paused (RX level)");
        ui->skedstoplabel->adjustSize();
    }
    // listen on that band (C#-style manual tune: rigctld, or the frequency label when tuned by hand)
    if (rxBandRow(m_dialMHz.toDouble()) != row) {
        tuneTo(f.mhz);
        if (rxBandRow(m_dialMHz.toDouble()) == row)
            skipDecodeAfterRetune();
    }
    const int level = f.rxLevel > 0 ? f.rxLevel : m_inLevel;
    {
        const QSignalBlocker b(ui->trackBarGain);
        ui->trackBarGain->setValue(level);
    }
    ui->FreqlistBox2->setEnabled(false);
    ui->EditRXbutton->setEnabled(false);
    ui->SaveAudiobutton->setEnabled(false);   // that saves the main level, which isn't on the slider now
    ui->RXAudiogroupBox->setTitle(QString("RX Audio - %1 MHz").arg(f.mhz, 0, 'g', 10));
    ui->panel2->show();
    trackBarGain_ValueChanged(level);   // level bar and label
}

void MainWindow::SaveRXAudiobutton_Click()
{
    if (m_rxEditRow < 0 || m_rxEditRow >= m_freqLevels.size()) {
        closeRxLevelEditor();
        return;
    }
    FrequencyLevel &f = m_freqLevels[m_rxEditRow];
    int level = qMax(1, ui->trackBarGain->value());
    if (level == m_inLevel
        && Msg::yesNo(this, "That is the same as the main RX level.\n"
                            "Use the main level on this band from now on (Y/N)?", "RX audio"))
        level = 0;   // follows the main level, even after it is changed
    if (!m_store.saveRxLevel(f.mhz, level)) {
        Msg::ok(this, "RX level not saved: " + m_store.lastError(), "RX audio");
        return;
    }
    f.rxLevel = level;
    closeRxLevelEditor();
}

void MainWindow::CancelRXAudiobutton_Click() { closeRxLevelEditor(); }

// The recording in progress started on the old band and is labelled with the new one when it ends,
// so its spots could be reported on the wrong band: skip that decode. Decoding resumes 5 s into the
// next cycle, whose recording is all on the new band. (RXblocktimer, as used for transmissions.)
void MainWindow::skipDecodeAfterRetune()
{
    if (!m_rx)
        return;
    m_rx->setBlockDecodes(true);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const qint64 ms = now.msecsTo(TxPlan::nextCycleStart(now).addSecs(5));
    RXblocktimer->start(int(qBound(qint64(1000), ms, qint64(130000))));
    Rx::debugLog("RX: retuned to " + m_dialMHz + " MHz for an RX level edit - this cycle's decode skipped");
}

void MainWindow::closeRxLevelEditor()
{
    m_rxEditRow = -1;
    if (m_rxPausedSked) {
        m_rxPausedSked = false;
        ui->noSkedcheckBox->setChecked(false);   // the next slot (looked up at odd :54) retunes as usual
    }
    ui->panel2->hide();
    ui->FreqlistBox2->setEnabled(true);
    ui->EditRXbutton->setEnabled(true);
    ui->SaveAudiobutton->setEnabled(true);
    if (!m_rxGroupTitle.isEmpty())
        ui->RXAudiogroupBox->setTitle(m_rxGroupTitle);
    {
        const QSignalBlocker b(ui->trackBarGain);
        ui->trackBarGain->setValue(m_inLevel);   // back to the main level
    }
    fillRxLevelList();   // shows the saved level and puts the current band's level back on the receiver
}

// C#: Monitorbutton - level meter for the selected input
void MainWindow::Monitorbutton_Click()
{
    startLevelMonitor(true);
}

// C#: button5 ("Stop")
void MainWindow::button5_Click()
{
    if (m_levelMon)
        m_levelMon->stop();
}

void MainWindow::wsprdbutton_Click()
{
    const QString dir = QFileDialog::getExistingDirectory(this, "Folder containing wsprd", m_wsprdPath);
    if (dir.isEmpty())
        return;
    m_wsprdPath = dir;
    ui->wsprdtextBox->setText(QDir::toNativeSeparators(dir));
#ifdef Q_OS_WIN
    const QString exe = "wsprd.exe";
#else
    const QString exe = "wsprd";
#endif
    if (!QFileInfo::exists(QDir(dir).filePath(exe)))
        Msg::timed(this, "Path does not contain " + exe, "", 3000);
    if (m_rx)
        m_rx->setWsprdPath(m_wsprdPath);
}

bool MainWindow::saveAudio()
{
    if (!m_rx)
        return false;
    RxSettings s;
    s.outputName = m_audioOutName;
    s.outputDevice = ui->audioOutlistBox->currentRow();
    s.inputName = m_audioInName;
    s.inputDevice = ui->audioInlistBox->currentRow();
    s.outLevel = m_outLevel;
    s.inLevel = m_inLevel;
    s.wsprdPath = m_wsprdPath;
    s.sameDevice = ui->samecheckBox->isChecked();
    return m_rx->store().saveRxSettings(s);
}

void MainWindow::SaveAudiobutton_Click()
{
    if (m_rx) {
        m_rx->setGain(m_gain);
        m_rx->setAudioDevice(m_audioInName);   // used from the next cycle
        m_rx->setWsprdPath(m_wsprdPath);
    }
    if (saveAudio())
        Msg::ok(this, "Audio settings saved", "RX audio");
    else
        Msg::ok(this, "Audio settings not saved: " + (m_rx ? m_rx->store().lastError() : QString()), "RX audio");
}
