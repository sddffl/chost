#pragma once

#include "core/Director.h"

#include <QWidget>

#include <array>
#include <vector>

class QLabel;
class QLineEdit;
class QPushButton;
class QSlider;

namespace chost {
class HostEngine;
class Session;
}

class SectionStripWidget;
class EnergyCurveWidget;

class KernelPanel : public QWidget {
    Q_OBJECT

public:
    explicit KernelPanel(QWidget* parent = nullptr);

    void refresh(const chost::Session& session, const chost::HostEngine& host, double playheadSec, double songDurationSec);
    void setPlayhead(double playheadSec, double songDurationSec, const chost::DirectorEval& eval);

signals:
    void directorEdited(const chost::DirectorState& state, const QString& undoText, const QString& mergeKey);
    void jumpRequested(double seconds);
    void autoBindRequested();
    void addSectionRequested();
    void syncMarkersRequested();

private:
    struct TrackMeta {
        chost::Uid uid = 0;
        QString name;
        bool isBus = false;
        bool isInstrument = false;
        struct PluginMeta {
            chost::Uid uid = 0;
            uint carlaId = 0;
            QString name;
            struct ParamMeta {
                uint32_t index = 0;
                QString name;
                float min = 0.0f;
                float max = 1.0f;
                float current = 0.0f;
            };
            std::vector<ParamMeta> params;
        };
        std::vector<PluginMeta> plugins;
        std::vector<std::pair<chost::Uid, QString>> sends;
    };

    void ensureSectionExists();
    void selectSection(int index);
    void updateSectionUi();
    void openBindingsDialog();
    void commitState(const QString& undoText, const QString& mergeKey = {});

    chost::DirectorState fState;
    chost::DirectorEval fEval;
    std::vector<chost::Track> fTracksSnapshot;
    std::vector<TrackMeta> fTrackMetas;
    double fTempo = 120.0;
    double fPlayhead = 0.0;
    double fSongDuration = 0.0;
    int fSelectedSection = 0;
    bool fUpdating = false;

    QLabel* fNowLabel = nullptr;
    QLabel* fNextLabel = nullptr;
    QLabel* fEnergyLabel = nullptr;
    QPushButton* fEnableBtn = nullptr;
    QPushButton* fFollowBtn = nullptr;
    QPushButton* fHoldBtn = nullptr;
    QPushButton* fJumpBtn = nullptr;
    QPushButton* fAutoBindBtn = nullptr;
    QPushButton* fBindingsBtn = nullptr;
    QPushButton* fSyncBtn = nullptr;
    QPushButton* fAddSectionBtn = nullptr;

    SectionStripWidget* fStrip = nullptr;
    QLabel* fNoteTag = nullptr;
    QLineEdit* fNoteEdit = nullptr;

    std::array<QPushButton*, 6> fScaleBtns{};
    std::array<QPushButton*, 7> fShapeBtns{};

    struct MacroRowUi {
        QLabel* bindBadge = nullptr;
        QLabel* valLabel = nullptr;
        QPushButton* rampBtn = nullptr;
        QSlider* startSlider = nullptr;
        QSlider* endSlider = nullptr;
    };
    std::array<MacroRowUi, chost::kMacroCount> fMacroUi{};

    EnergyCurveWidget* fCurveWidget = nullptr;
    QLabel* fCurveSummary = nullptr;
};
