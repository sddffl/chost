// AI > pitch correction: tools/chost_tune.py puts a vocal (or any solo line) in tune note by note and
// keeps its vibrato and slides. The tuned take replaces the track's sound, its inserts and fader stay, and
// the A/B switch goes back to the original at any time.

#pragma once

#include "ScriptJob.h"

#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QWidget>

#include <map>
#include <vector>

class QCheckBox;
class QComboBox;
class QLabel;
class QMouseEvent;
class QProgressBar;
class QPushButton;
class QScrollArea;
class QSlider;

// What was sung (grey), corrected pitch (orange), and hand-drawn F0 xiqang glide curve (cyan) over the key's notes.
class PitchView : public QWidget {
    Q_OBJECT

public:
    struct Note {
        double start, end, sung, corrected; // seconds, MIDI numbers
    };
    enum class BrushMode { Off, Draw, Erase };

    explicit PitchView(QWidget* parent = nullptr);
    void setScale(const QList<int>& pitchClasses); // empty: every semitone
    void setNotes(const std::vector<Note>& notes);
    void setCurves(double hop, const std::vector<float>& sung, const std::vector<float>& tuned);
    void setBrushMode(BrushMode mode);
    BrushMode brushMode() const { return fBrush; }
    void clearCustomCurve();
    bool hasCustomCurve() const { return !fCustomPoints.empty(); }
    QJsonArray customPointsJson() const;
    void clear();

signals:
    void customCurveChanged(bool hasCurve);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;

private:
    void fit();
    void applyBrushAt(const QPointF& pos, bool interpolateFromLast);
    double xToSeconds(double x) const;
    double yToPitch(double y) const;

    QList<int> fScale;
    std::vector<Note> fNotes;
    std::vector<float> fSung, fTuned;
    std::map<int, float> fCustomPoints; // frame index -> hand-drawn MIDI pitch
    BrushMode fBrush = BrushMode::Off;
    bool fPainting = false;
    int fLastFrame = -1;
    float fLastPitch = 0.0f;
    double fHop = 0.01;
    double fLow = 55.0, fHigh = 79.0;
};

class TuneDialog : public QDialog {
    Q_OBJECT

public:
    struct Source {
        QString name;
        QString file; // the original take, never the tuned one
        bool vocal;   // a vocal stem: the first choice
    };

    // key: the project's, e.g. "A minor", empty when unknown
    TuneDialog(const std::vector<Source>& sources, int selected, const QString& key, QWidget* parent = nullptr);

    void setAutoStart(bool autoStart); // start right away (tests)
    void setListening(bool tuned);     // the A/B switch, as the track is now
    void runAnalyzeOnly();             // detect F0 & notes without modifying audio (MCP ai_f0_analyze)
    void runF0Curve(const QJsonObject& curveSpec, bool autoTuneFirst); // apply custom F0 curve/glides (MCP ai_f0_edit)
    QJsonArray lastNotesJson() const;
    QString lastKey() const { return fFoundKey; }

    static QString tunedFileFor(const QString& original); // where the tuned take of a file goes

signals:
    void aboutToStart(const QString& original); // the track should play the original: its tuned file is rewritten
    void tuned(const QString& original, const QString& tunedFile);
    void listen(const QString& original, bool tuned); // A/B
    void playToggled();

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    void start();
    void startWithCurve(const QJsonObject& curveSpec, bool autoTuneFirst, bool analyzeOnly);
    void applyCustomCurve();
    void finish(bool ok, const QString& message);
    void showResult(const QString& key, const QString& value);
    void applyPreset();
    void setBusy(bool busy);
    QList<int> scaleOf(const QString& key) const;
    QString chosenKey() const;          // as tools/chost_tune.py takes it: "A minor", "auto" or empty
    static QString keyName(const QString& key); // "A minor" -> "A 小调"

    std::vector<Source> fSources;
    QString fProjectKey;
    ScriptJob fScript;
    QString fOriginal;
    QString fOutput;
    QString fOutputPartial;
    QString fCurveFile;
    std::vector<PitchView::Note> fNotes;
    std::vector<float> fSungCurve;
    QString fFoundKey; // what --key auto heard
    bool fBusy = false;
    bool fDone = false;
    bool fNotSolo = false;
    bool fAnalyzeOnlyRun = false;

    QComboBox* fTrack = nullptr;
    QComboBox* fKey = nullptr;
    QCheckBox* fStrict = nullptr;
    QComboBox* fPreset = nullptr;
    QSlider* fStrength = nullptr;
    QLabel* fStrengthLabel = nullptr;
    QLabel* fStatus = nullptr;
    QProgressBar* fProgress = nullptr;
    QLabel* fResult = nullptr;
    QScrollArea* fScroll = nullptr;
    PitchView* fView = nullptr;
    QPushButton* fDrawBrush = nullptr;
    QPushButton* fEraseBrush = nullptr;
    QPushButton* fClearCurve = nullptr;
    QPushButton* fApplyCurve = nullptr;
    QPushButton* fStart = nullptr;
    QPushButton* fCancel = nullptr;
    QPushButton* fAB = nullptr;
    QPushButton* fPlay = nullptr;
    QPushButton* fOpenFolder = nullptr;
};
