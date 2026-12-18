#include "KernelPanel.h"

#include "core/HostEngine.h"
#include "core/Session.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPoint>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSlider>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

const char* const kStyleSheet = R"(
KernelPanel, QWidget#KernelRoot {
    background-color: #08090B;
    color: #DCE2EC;
    font-family: "Consolas", "JetBrains Mono", "Microsoft YaHei UI", monospace;
    font-size: 11px;
}
QScrollArea {
    background-color: #08090B;
    border: none;
}
QLabel {
    color: #DCE2EC;
    background: transparent;
}
QPushButton {
    background-color: #111419;
    color: #C4CBD6;
    border: 1px solid #252A34;
    padding: 3px 8px;
    font-size: 10px;
    font-weight: bold;
}
QPushButton:hover {
    background-color: #1A1F28;
    color: #FFFFFF;
    border-color: #465062;
}
QPushButton:checked {
    background-color: #2B0D10;
    color: #FFFFFF;
    border: 1px solid #E53935;
}
QPushButton#KernelActiveToggle:checked {
    background-color: #C62828;
    color: #FFFFFF;
    border: 1px solid #FF5252;
}
QLineEdit {
    background-color: #050608;
    color: #FFFFFF;
    border: 1px solid #252A34;
    padding: 3px 7px;
    font-size: 11px;
}
QLineEdit:focus {
    border: 1px solid #E53935;
}
QSlider::groove:horizontal {
    height: 4px;
    background: #1C2029;
    border: 1px solid #282D38;
}
QSlider::sub-page:horizontal {
    background: #E53935;
}
QSlider::handle:horizontal {
    background: #F4F6FA;
    border: 1px solid #E53935;
    width: 9px;
    margin: -5px 0;
}
QSlider::handle:horizontal:hover {
    background: #FF4444;
    border-color: #FFFFFF;
}
)";

QString macroDisplayName(chost::MacroId id)
{
    switch (id)
    {
    case chost::MacroId::Energy: return QStringLiteral("ENERGY");
    case chost::MacroId::Density: return QStringLiteral("DENSITY");
    case chost::MacroId::Bright: return QStringLiteral("BRIGHT");
    case chost::MacroId::Space: return QStringLiteral("SPACE");
    case chost::MacroId::Tension: return QStringLiteral("TENSION");
    case chost::MacroId::Drive: return QStringLiteral("DRIVE");
    case chost::MacroId::Morph: return QStringLiteral("MORPH");
    case chost::MacroId::Weight: return QStringLiteral("WEIGHT");
    case chost::MacroId::Count: break;
    }
    return QStringLiteral("ENERGY");
}

QString shapeDisplayName(chost::EnergyShape sh)
{
    switch (sh)
    {
    case chost::EnergyShape::Hold: return QStringLiteral("HOLD");
    case chost::EnergyShape::Hit: return QStringLiteral("HIT");
    case chost::EnergyShape::Stairs: return QStringLiteral("STAIRS");
    case chost::EnergyShape::Arc: return QStringLiteral("ARC");
    case chost::EnergyShape::Late: return QStringLiteral("LATE");
    case chost::EnergyShape::Dip: return QStringLiteral("DIP");
    case chost::EnergyShape::Cut: return QStringLiteral("CUT");
    case chost::EnergyShape::Count: break;
    }
    return QStringLiteral("HOLD");
}

QString scaleDisplayName(chost::DirectorScale sc)
{
    switch (sc)
    {
    case chost::DirectorScale::Written: return QStringLiteral("WRITTEN");
    case chost::DirectorScale::Major: return QStringLiteral("MAJOR");
    case chost::DirectorScale::Minor: return QStringLiteral("MINOR");
    case chost::DirectorScale::Pentatonic: return QStringLiteral("PENTA");
    case chost::DirectorScale::Phrygian: return QStringLiteral("PHRYGIAN");
    case chost::DirectorScale::Locrian: return QStringLiteral("LOCRIAN");
    case chost::DirectorScale::Count: break;
    }
    return QStringLiteral("WRITTEN");
}

} // namespace

class SectionStripWidget : public QWidget {
public:
    std::function<void(int)> onSelect;
    std::function<void(int)> onJump;

    explicit SectionStripWidget(QWidget* parent = nullptr) : QWidget(parent)
    {
        setFixedHeight(40);
        setCursor(Qt::PointingHandCursor);
    }

    void setData(const chost::DirectorState& state, int selected, int playing, double tempo)
    {
        fState = state;
        fSelected = selected;
        fPlaying = playing;
        fTempo = tempo;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(rect(), QColor(0x06, 0x07, 0x09));
        p.setPen(QColor(0x22, 0x26, 0x2E));
        p.drawRect(rect().adjusted(0, 0, -1, -1));

        const int count = static_cast<int>(fState.sections.size());
        if (count == 0)
        {
            p.setPen(QColor(0x78, 0x80, 0x8C));
            p.drawText(rect().adjusted(8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft,
                       QStringLiteral("NO SECTIONS — CLICK + SECTION OR SYNC MARKERS"));
            return;
        }

        const int gap = 3;
        const int pad = 3;
        const int avail = std::max(40, width() - pad * 2 - gap * (count - 1));
        const int cardW = std::max(56, avail / count);

        for (int i = 0; i < count; ++i)
        {
            const chost::DirectorSection& sec = fState.sections[static_cast<size_t>(i)];
            const int x = pad + i * (cardW + gap);
            const QRect card(x, pad, cardW, height() - pad * 2);
            const bool isSel = (i == fSelected);
            const bool isPlay = (i == fPlaying);

            QColor bg(0x10, 0x13, 0x18);
            if (isPlay)
                bg = QColor(0x28, 0x0D, 0x10);
            else if (isSel)
                bg = QColor(0x17, 0x1B, 0x23);
            p.fillRect(card, bg);

            // Energy mini bar at bottom of card
            const float avgE = 0.5f * (sec.macros[0].start + sec.macros[0].end);
            const int barW = static_cast<int>((card.width() - 4) * std::clamp(avgE / 100.0f, 0.0f, 1.0f));
            p.fillRect(QRect(card.left() + 2, card.bottom() - 4, barW, 2),
                       isPlay ? QColor(0xFF, 0x2E, 0x2E) : QColor(0x90, 0x99, 0xA8));

            p.setPen(isPlay ? QColor(0xFF, 0x2E, 0x2E) : (isSel ? QColor(0xF0, 0xF4, 0xFA) : QColor(0x26, 0x2B, 0x36)));
            p.drawRect(card.adjusted(0, 0, -1, -1));

            const int barNum = static_cast<int>(std::floor(sec.startSeconds * fTempo / 240.0)) + 1;
            const QString title = QStringLiteral("%1 %2").arg(i + 1, 2, 10, QLatin1Char('0'))
                                      .arg(QString::fromStdString(sec.name));
            p.setPen(isPlay || isSel ? QColor(0xFF, 0xFF, 0xFF) : QColor(0xB8, 0xC0, 0xCC));
            p.drawText(card.adjusted(5, 2, -5, -14), Qt::AlignLeft | Qt::AlignVCenter,
                       p.fontMetrics().elidedText(title, Qt::ElideRight, card.width() - 10));

            p.setPen(QColor(0x7C, 0x85, 0x94));
            p.drawText(card.adjusted(5, 14, -5, -5), Qt::AlignLeft | Qt::AlignVCenter,
                       QStringLiteral("B%1 · %2").arg(barNum).arg(shapeDisplayName(sec.energyShape)));
        }
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        const int idx = hitTest(event->pos().x());
        if (idx >= 0 && onSelect)
            onSelect(idx);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        const int idx = hitTest(event->pos().x());
        if (idx >= 0 && onJump)
            onJump(idx);
    }

private:
    int hitTest(int x) const
    {
        const int count = static_cast<int>(fState.sections.size());
        if (count == 0)
            return -1;
        const int gap = 3;
        const int pad = 3;
        const int avail = std::max(40, width() - pad * 2 - gap * (count - 1));
        const int cardW = std::max(56, avail / count);
        for (int i = 0; i < count; ++i)
        {
            const int left = pad + i * (cardW + gap);
            if (x >= left && x <= left + cardW)
                return i;
        }
        return -1;
    }

    chost::DirectorState fState;
    int fSelected = 0;
    int fPlaying = -1;
    double fTempo = 120.0;
};

class EnergyCurveWidget : public QWidget {
public:
    std::function<void(int)> onSelectSection;

    explicit EnergyCurveWidget(QWidget* parent = nullptr) : QWidget(parent)
    {
        setMinimumHeight(106);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    void setData(const chost::DirectorState& state, int selected, double playhead, double duration, const chost::DirectorEval& eval)
    {
        fState = state;
        fSelected = selected;
        fPlayhead = playhead;
        fDuration = duration;
        fEval = eval;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRect r = rect().adjusted(1, 1, -1, -1);
        p.fillRect(rect(), QColor(0x05, 0x06, 0x08));

        // Oscilloscope grid
        p.setPen(QPen(QColor(0x18, 0x1C, 0x24), 1));
        for (int level : {25, 50, 75})
        {
            const int y = r.bottom() - static_cast<int>(r.height() * (level / 100.0));
            p.drawLine(r.left(), y, r.right(), y);
        }
        for (int k = 1; k < 8; ++k)
        {
            const int x = r.left() + r.width() * k / 8;
            p.drawLine(x, r.top(), x, r.bottom());
        }

        const int n = static_cast<int>(fState.sections.size());
        if (n == 0)
        {
            p.setPen(QColor(0x22, 0x26, 0x2E));
            p.drawRect(r);
            return;
        }

        double totalEnd = std::max(fDuration, fState.sections.back().startSeconds + 8.0);
        if (totalEnd <= 0.1)
            totalEnd = 16.0;

        for (int i = 0; i < n; ++i)
        {
            const chost::DirectorSection& sec = fState.sections[static_cast<size_t>(i)];
            const double s0 = sec.startSeconds;
            const double s1 = (i + 1 < n) ? fState.sections[static_cast<size_t>(i + 1)].startSeconds : totalEnd;
            const int x0 = r.left() + static_cast<int>((s0 / totalEnd) * r.width());
            const int x1 = r.left() + static_cast<int>((s1 / totalEnd) * r.width());
            const int segW = std::max(4, x1 - x0);
            const bool isSel = (i == fSelected);

            if (i > 0)
            {
                p.setPen(QPen(QColor(0x28, 0x2E, 0x3A), 1, Qt::DashLine));
                p.drawLine(x0, r.top(), x0, r.bottom());
            }

            QPainterPath strokePath;
            QPainterPath fillPath;
            const int samples = std::max(16, segW / 3);
            const auto& m = sec.macros[static_cast<size_t>(chost::MacroId::Energy)];
            for (int s = 0; s <= samples; ++s)
            {
                const float t = static_cast<float>(s) / static_cast<float>(samples);
                const float val = chost::evaluateEnergyShape(sec.energyShape, t, m.start, m.end);
                const double px = x0 + segW * static_cast<double>(t);
                const double py = r.bottom() - 4 - (r.height() - 10) * (val / 100.0);
                if (s == 0)
                {
                    strokePath.moveTo(px, py);
                    fillPath.moveTo(px, r.bottom());
                    fillPath.lineTo(px, py);
                }
                else
                {
                    strokePath.lineTo(px, py);
                    fillPath.lineTo(px, py);
                }
            }
            fillPath.lineTo(x0 + segW, r.bottom());
            fillPath.closeSubpath();

            if (isSel)
            {
                p.fillPath(fillPath, QColor(229, 57, 53, 45));
                p.setPen(QPen(QColor(0xFF, 0x2E, 0x2E), 2.0));
            }
            else
            {
                p.fillPath(fillPath, QColor(220, 226, 236, 16));
                p.setPen(QPen(QColor(0xDC, 0xE2, 0xEC), 1.4));
            }
            p.drawPath(strokePath);
        }

        // Playhead cursor
        const double clampedPos = std::clamp(fPlayhead, 0.0, totalEnd);
        const int phX = r.left() + static_cast<int>((clampedPos / totalEnd) * r.width());
        p.setPen(QPen(QColor(0xFF, 0x2E, 0x2E), 1.5));
        p.drawLine(phX, r.top(), phX, r.bottom());

        const double py = r.bottom() - 4 - (r.height() - 10) * (std::clamp(fEval.energy, 0.0f, 100.0f) / 100.0);
        p.setBrush(QColor(0xFF, 0x2E, 0x2E));
        p.setPen(QPen(QColor(0xFF, 0xFF, 0xFF), 1.2));
        p.drawEllipse(QPointF(phX, py), 3.5, 3.5);
        p.setBrush(Qt::NoBrush);

        p.setPen(QColor(0x25, 0x2A, 0x34));
        p.drawRect(r);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        const int n = static_cast<int>(fState.sections.size());
        if (n == 0 || !onSelectSection)
            return;
        const double totalEnd = std::max({fDuration, fState.sections.back().startSeconds + 8.0, 16.0});
        const double sec = std::clamp(static_cast<double>(event->pos().x()) / std::max(1, width()), 0.0, 1.0) * totalEnd;
        int picked = 0;
        for (int i = 0; i < n; ++i)
            if (fState.sections[static_cast<size_t>(i)].startSeconds <= sec + 1e-4)
                picked = i;
        onSelectSection(picked);
    }

private:
    chost::DirectorState fState;
    chost::DirectorEval fEval;
    int fSelected = 0;
    double fPlayhead = 0.0;
    double fDuration = 0.0;
};

KernelPanel::KernelPanel(QWidget* parent)
    : QWidget(parent)
{
    setStyleSheet(QString::fromLatin1(kStyleSheet));

    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setSpacing(0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    outer->addWidget(scroll);

    auto* root = new QWidget;
    root->setObjectName(QStringLiteral("KernelRoot"));
    scroll->setWidget(root);

    auto* layout = new QVBoxLayout(root);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(5);

    // 1. Top status & control bar
    auto* topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    fNowLabel = new QLabel(QStringLiteral("NOW —"));
    fNowLabel->setStyleSheet(QStringLiteral("color:#FFFFFF; font-size:12px; font-weight:bold;"));
    fNextLabel = new QLabel(QStringLiteral("NEXT —"));
    fNextLabel->setStyleSheet(QStringLiteral("color:#8A93A2; font-size:11px;"));
    fEnergyLabel = new QLabel(QStringLiteral("ENERGY 70"));
    fEnergyLabel->setStyleSheet(QStringLiteral("color:#FF2E2E; font-size:11px; font-weight:bold;"));

    topBar->addWidget(fNowLabel);
    topBar->addWidget(fNextLabel);
    topBar->addWidget(fEnergyLabel);
    topBar->addStretch();

    fEnableBtn = new QPushButton(QStringLiteral("KERNEL OFF"));
    fEnableBtn->setObjectName(QStringLiteral("KernelActiveToggle"));
    fEnableBtn->setCheckable(true);
    connect(fEnableBtn, &QPushButton::toggled, this, [this](bool on) {
        if (fUpdating)
            return;
        fState.enabled = on;
        fEnableBtn->setText(on ? QStringLiteral("KERNEL ON") : QStringLiteral("KERNEL OFF"));
        commitState(on ? QStringLiteral("启用 Kernel 导演") : QStringLiteral("旁路 Kernel 导演"));
    });

    fFollowBtn = new QPushButton(QStringLiteral("FOLLOW"));
    fFollowBtn->setCheckable(true);
    fHoldBtn = new QPushButton(QStringLiteral("HOLD"));
    fHoldBtn->setCheckable(true);
    connect(fFollowBtn, &QPushButton::clicked, this, [this] {
        fState.followPlayhead = true;
        commitState(QStringLiteral("Kernel 跟随播放头"));
    });
    connect(fHoldBtn, &QPushButton::clicked, this, [this] {
        fState.followPlayhead = false;
        fState.holdSection = std::clamp(fSelectedSection, 0, std::max(0, static_cast<int>(fState.sections.size()) - 1));
        commitState(QStringLiteral("Kernel 锁定段落"));
    });

    fJumpBtn = new QPushButton(QStringLiteral("JUMP TO"));
    connect(fJumpBtn, &QPushButton::clicked, this, [this] {
        if (fSelectedSection >= 0 && fSelectedSection < static_cast<int>(fState.sections.size()))
            emit jumpRequested(fState.sections[static_cast<size_t>(fSelectedSection)].startSeconds);
    });

    fAutoBindBtn = new QPushButton(QStringLiteral("AUTO-BIND"));
    connect(fAutoBindBtn, &QPushButton::clicked, this, &KernelPanel::autoBindRequested);

    fBindingsBtn = new QPushButton(QStringLiteral("BINDINGS (0)"));
    connect(fBindingsBtn, &QPushButton::clicked, this, &KernelPanel::openBindingsDialog);

    fSyncBtn = new QPushButton(QStringLiteral("SYNC MARKERS"));
    connect(fSyncBtn, &QPushButton::clicked, this, &KernelPanel::syncMarkersRequested);

    for (QPushButton* btn : {fEnableBtn, fFollowBtn, fHoldBtn, fJumpBtn, fAutoBindBtn, fBindingsBtn, fSyncBtn})
        topBar->addWidget(btn);
    layout->addLayout(topBar);

    // 2. Section strip + +SECTION
    auto* stripRow = new QHBoxLayout;
    stripRow->setSpacing(4);
    fStrip = new SectionStripWidget(this);
    fStrip->onSelect = [this](int idx) { selectSection(idx); };
    fStrip->onJump = [this](int idx) {
        selectSection(idx);
        if (idx >= 0 && idx < static_cast<int>(fState.sections.size()))
            emit jumpRequested(fState.sections[static_cast<size_t>(idx)].startSeconds);
    };
    stripRow->addWidget(fStrip, 1);

    fAddSectionBtn = new QPushButton(QStringLiteral("+ SECTION"));
    fAddSectionBtn->setFixedHeight(40);
    connect(fAddSectionBtn, &QPushButton::clicked, this, &KernelPanel::addSectionRequested);
    stripRow->addWidget(fAddSectionBtn);
    layout->addLayout(stripRow);

    // 3. PRESS N directive row
    auto* noteRow = new QHBoxLayout;
    noteRow->setSpacing(6);
    fNoteTag = new QLabel(QStringLiteral("NOTE 01"));
    fNoteTag->setStyleSheet(QStringLiteral("background:#151820; border:1px solid #282E3A; padding:3px 6px; color:#FF5252; font-weight:bold;"));
    fNoteEdit = new QLineEdit;
    fNoteEdit->setPlaceholderText(QStringLiteral("PRESS N AND SAY WHAT THIS SECTION SHOULD DO..."));
    connect(fNoteEdit, &QLineEdit::editingFinished, this, [this] {
        if (fUpdating)
            return;
        ensureSectionExists();
        const int idx = std::clamp(fSelectedSection, 0, static_cast<int>(fState.sections.size()) - 1);
        const std::string text = fNoteEdit->text().trimmed().toStdString();
        if (fState.sections[static_cast<size_t>(idx)].directive != text)
        {
            fState.sections[static_cast<size_t>(idx)].directive = text;
            commitState(QStringLiteral("Kernel 导演批注"));
        }
    });
    auto* nShortcut = new QShortcut(QKeySequence(Qt::Key_N), this);
    nShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(nShortcut, &QShortcut::activated, this, [this] {
        fNoteEdit->setFocus();
        fNoteEdit->selectAll();
    });
    noteRow->addWidget(fNoteTag);
    noteRow->addWidget(fNoteEdit, 1);
    layout->addLayout(noteRow);

    // 4. 12 Semantic Action Buttons
    auto* actionRow = new QHBoxLayout;
    actionRow->setSpacing(3);
    struct ActionDef { const char* label; const char* cmd; };
    const ActionDef actions[] = {
        {"+ENERGY", "+energy"}, {"-ENERGY", "-energy"}, {"HARDER", "harder"}, {"SOFTER", "softer"},
        {"DARKER", "darker"}, {"BRIGHTER", "brighter"}, {"DENSER", "denser"}, {"SPARSER", "sparser"},
        {"BUILD", "build"}, {"BREAK", "break"}, {"FILL", "fill"}, {"STRIP", "strip"}
    };
    for (const auto& a : actions)
    {
        auto* b = new QPushButton(QString::fromLatin1(a.label));
        b->setMinimumWidth(52);
        const std::string cmd = a.cmd;
        connect(b, &QPushButton::clicked, this, [this, cmd, lbl = QString::fromLatin1(a.label)] {
            ensureSectionExists();
            const bool wholeSong = (QApplication::keyboardModifiers() & Qt::ShiftModifier) != 0;
            if (chost::applyDirectorAction(fState, fSelectedSection, cmd, wholeSong, fTracksSnapshot))
                commitState(QStringLiteral("Kernel %1%2").arg(lbl, wholeSong ? QStringLiteral(" (全曲)") : QString()));
        });
        actionRow->addWidget(b);
    }
    auto* hintLbl = new QLabel(QStringLiteral("SHIFT=ALL"));
    hintLbl->setStyleSheet(QStringLiteral("color:#6F7785; font-size:9px; padding-left:4px;"));
    actionRow->addWidget(hintLbl);
    layout->addLayout(actionRow);

    // 5. Bottom Dual Columns: Left Macros + Right Oscilloscope
    auto* bottomSplit = new QHBoxLayout;
    bottomSplit->setSpacing(10);

    // Left: Scale + 8 Macros in 2x4 grid
    auto* leftBox = new QWidget;
    auto* leftLayout = new QVBoxLayout(leftBox);
    leftLayout->setContentsMargins(0, 2, 0, 0);
    leftLayout->setSpacing(4);

    auto* scaleRow = new QHBoxLayout;
    scaleRow->setSpacing(3);
    auto* scaleTag = new QLabel(QStringLiteral("SCALE"));
    scaleTag->setStyleSheet(QStringLiteral("color:#78808C; font-size:10px; font-weight:bold;"));
    scaleRow->addWidget(scaleTag);
    for (int i = 0; i < static_cast<int>(chost::DirectorScale::Count); ++i)
    {
        const auto sc = static_cast<chost::DirectorScale>(i);
        auto* sb = new QPushButton(scaleDisplayName(sc));
        sb->setCheckable(true);
        sb->setStyleSheet(QStringLiteral("padding:2px 6px; font-size:9px;"));
        connect(sb, &QPushButton::clicked, this, [this, sc] {
            ensureSectionExists();
            const int idx = std::clamp(fSelectedSection, 0, static_cast<int>(fState.sections.size()) - 1);
            fState.sections[static_cast<size_t>(idx)].scaleMode = sc;
            commitState(QStringLiteral("Kernel 音阶模式"));
        });
        fScaleBtns[static_cast<size_t>(i)] = sb;
        scaleRow->addWidget(sb);
    }
    scaleRow->addStretch();
    leftLayout->addLayout(scaleRow);

    auto* macroGrid = new QGridLayout;
    macroGrid->setHorizontalSpacing(10);
    macroGrid->setVerticalSpacing(4);

    for (int m = 0; m < chost::kMacroCount; ++m)
    {
        const int col = m / 4;
        const int row = m % 4;
        auto* cell = new QWidget;
        cell->setStyleSheet(QStringLiteral("background:#0D0F13; border:1px solid #1E232B;"));
        auto* cellLayout = new QVBoxLayout(cell);
        cellLayout->setContentsMargins(6, 3, 6, 4);
        cellLayout->setSpacing(2);

        auto* head = new QHBoxLayout;
        head->setSpacing(4);
        auto* nameLbl = new QLabel(macroDisplayName(static_cast<chost::MacroId>(m)));
        nameLbl->setStyleSheet(QStringLiteral("color:#DCE2EC; font-size:10px; font-weight:bold; border:none;"));
        auto* bindBadge = new QLabel(QStringLiteral("[0]"));
        bindBadge->setStyleSheet(QStringLiteral("color:#78808C; font-size:9px; border:none;"));
        auto* valLabel = new QLabel(QStringLiteral("50"));
        valLabel->setStyleSheet(QStringLiteral("color:#FF5252; font-size:10px; font-weight:bold; border:none;"));
        auto* rampBtn = new QPushButton(QStringLiteral(">"));
        rampBtn->setCheckable(true);
        rampBtn->setFixedSize(18, 16);
        rampBtn->setToolTip(QStringLiteral("展开起止渐变 (Start > End)"));
        rampBtn->setStyleSheet(QStringLiteral("padding:0px; font-size:9px;"));

        head->addWidget(nameLbl);
        head->addWidget(bindBadge);
        head->addStretch();
        head->addWidget(valLabel);
        head->addWidget(rampBtn);
        cellLayout->addLayout(head);

        auto* sliders = new QHBoxLayout;
        sliders->setSpacing(4);
        auto* startS = new QSlider(Qt::Horizontal);
        startS->setRange(0, 100);
        auto* endS = new QSlider(Qt::Horizontal);
        endS->setRange(0, 100);
        endS->setVisible(false);

        sliders->addWidget(startS, 1);
        sliders->addWidget(endS, 1);
        cellLayout->addLayout(sliders);

        const QString mName = macroDisplayName(static_cast<chost::MacroId>(m));
        connect(rampBtn, &QPushButton::toggled, this, [this, m, endS](bool on) {
            endS->setVisible(on);
            if (!fUpdating && !on)
            {
                ensureSectionExists();
                const int idx = std::clamp(fSelectedSection, 0, static_cast<int>(fState.sections.size()) - 1);
                auto& rng = fState.sections[static_cast<size_t>(idx)].macros[static_cast<size_t>(m)];
                if (rng.end != rng.start)
                {
                    rng.end = rng.start;
                    commitState(QStringLiteral("Kernel 宏 %1").arg(macroDisplayName(static_cast<chost::MacroId>(m))));
                }
            }
        });
        connect(startS, &QSlider::valueChanged, this, [this, m, mName, rampBtn](int v) {
            if (fUpdating)
                return;
            ensureSectionExists();
            const int idx = std::clamp(fSelectedSection, 0, static_cast<int>(fState.sections.size()) - 1);
            auto& rng = fState.sections[static_cast<size_t>(idx)].macros[static_cast<size_t>(m)];
            rng.start = static_cast<float>(v);
            if (!rampBtn->isChecked())
                rng.end = rng.start;
            commitState(QStringLiteral("Kernel %1").arg(mName), QStringLiteral("kernel-m%1-s%2").arg(m).arg(idx));
        });
        connect(endS, &QSlider::valueChanged, this, [this, m, mName](int v) {
            if (fUpdating)
                return;
            ensureSectionExists();
            const int idx = std::clamp(fSelectedSection, 0, static_cast<int>(fState.sections.size()) - 1);
            fState.sections[static_cast<size_t>(idx)].macros[static_cast<size_t>(m)].end = static_cast<float>(v);
            commitState(QStringLiteral("Kernel %1").arg(mName), QStringLiteral("kernel-m%1-e%2").arg(m).arg(idx));
        });

        fMacroUi[static_cast<size_t>(m)] = {bindBadge, valLabel, rampBtn, startS, endS};
        macroGrid->addWidget(cell, row, col);
    }
    leftLayout->addLayout(macroGrid, 1);

    // Right: SHAPE OF ENERGY oscilloscope
    auto* rightBox = new QWidget;
    auto* rightLayout = new QVBoxLayout(rightBox);
    rightLayout->setContentsMargins(0, 2, 0, 0);
    rightLayout->setSpacing(4);

    auto* curveHead = new QHBoxLayout;
    auto* curveTitle = new QLabel(QStringLiteral("SHAPE OF ENERGY"));
    curveTitle->setStyleSheet(QStringLiteral("color:#DCE2EC; font-size:10px; font-weight:bold;"));
    fCurveSummary = new QLabel(QStringLiteral("HOLD · 70"));
    fCurveSummary->setStyleSheet(QStringLiteral("color:#FF5252; font-size:10px; font-weight:bold;"));
    curveHead->addWidget(curveTitle);
    curveHead->addStretch();
    curveHead->addWidget(fCurveSummary);
    rightLayout->addLayout(curveHead);

    fCurveWidget = new EnergyCurveWidget(this);
    fCurveWidget->onSelectSection = [this](int idx) { selectSection(idx); };
    rightLayout->addWidget(fCurveWidget, 1);

    auto* shapeRow = new QHBoxLayout;
    shapeRow->setSpacing(3);
    for (int i = 0; i < static_cast<int>(chost::EnergyShape::Count); ++i)
    {
        const auto sh = static_cast<chost::EnergyShape>(i);
        auto* b = new QPushButton(shapeDisplayName(sh));
        b->setCheckable(true);
        b->setStyleSheet(QStringLiteral("padding:2px 5px; font-size:9px;"));
        connect(b, &QPushButton::clicked, this, [this, sh] {
            ensureSectionExists();
            const int idx = std::clamp(fSelectedSection, 0, static_cast<int>(fState.sections.size()) - 1);
            fState.sections[static_cast<size_t>(idx)].energyShape = sh;
            commitState(QStringLiteral("Kernel 能量曲线 %1").arg(shapeDisplayName(sh)));
        });
        fShapeBtns[static_cast<size_t>(i)] = b;
        shapeRow->addWidget(b);
    }
    rightLayout->addLayout(shapeRow);

    bottomSplit->addWidget(leftBox, 11);
    bottomSplit->addWidget(rightBox, 9);
    layout->addLayout(bottomSplit, 1);
}

void KernelPanel::refresh(const chost::Session& session, const chost::HostEngine& host, double playheadSec, double songDurationSec)
{
    fState = session.director();
    fTracksSnapshot = session.tracks();
    fTempo = session.tempo();
    fPlayhead = playheadSec;
    fSongDuration = songDurationSec;
    fEval = session.lastDirectorEval();

    fTrackMetas.clear();
    for (const chost::Track& t : fTracksSnapshot)
    {
        TrackMeta tm;
        tm.uid = t.uid;
        tm.name = QString::fromStdString(t.name);
        tm.isBus = (t.kind == chost::TrackKind::Bus);
        tm.isInstrument = (t.kind == chost::TrackKind::Instrument);

        for (const chost::Send& s : t.sends)
        {
            const int bIdx = session.trackOf(s.bus);
            if (bIdx >= 0)
                tm.sends.emplace_back(s.bus, QString::fromStdString(fTracksSnapshot[static_cast<size_t>(bIdx)].name));
        }

        auto addPlugin = [&](uint id, const QString& prefix) {
            const chost::RackSlot slot = host.slot(id);
            const chost::Uid pUid = session.pluginUidOf(id);
            if (pUid == 0)
                return;
            TrackMeta::PluginMeta pm;
            pm.uid = pUid;
            pm.carlaId = id;
            pm.name = prefix + QString::fromStdString(slot.name);
            for (const chost::ParamInfo& p : host.parameters(id))
            {
                if (!p.isOutput && p.max > p.min)
                    pm.params.push_back({p.index, QString::fromStdString(p.name), p.min, p.max, host.parameterValue(id, p.index)});
            }
            tm.plugins.push_back(std::move(pm));
        };
        if (tm.isInstrument && t.instrument >= 0)
            addPlugin(static_cast<uint>(t.instrument), QStringLiteral("[乐器] "));
        for (uint ins : t.inserts)
            addPlugin(ins, QStringLiteral("[插入] "));
        fTrackMetas.push_back(std::move(tm));
    }

    if (fState.sections.empty())
    {
        chost::DirectorSection def;
        def.name = "全曲";
        fState.sections.push_back(def);
    }
    if (fSelectedSection < 0 || fSelectedSection >= static_cast<int>(fState.sections.size()))
        fSelectedSection = 0;

    updateSectionUi();
    setPlayhead(playheadSec, songDurationSec, fEval);
}

void KernelPanel::setPlayhead(double playheadSec, double songDurationSec, const chost::DirectorEval& eval)
{
    fPlayhead = playheadSec;
    fSongDuration = songDurationSec;
    fEval = eval;

    const int n = static_cast<int>(fState.sections.size());
    const int active = (eval.sectionIndex >= 0 && eval.sectionIndex < n) ? eval.sectionIndex : 0;
    if (n > 0)
    {
        const chost::DirectorSection& cur = fState.sections[static_cast<size_t>(active)];
        fNowLabel->setText(QStringLiteral("NOW %1 %2").arg(active + 1, 2, 10, QLatin1Char('0'))
                               .arg(QString::fromStdString(cur.name)));
        if (active + 1 < n)
        {
            const chost::DirectorSection& nxt = fState.sections[static_cast<size_t>(active + 1)];
            const double secLeft = std::max(0.0, nxt.startSeconds - playheadSec);
            const double barsLeft = secLeft * fTempo / 240.0;
            fNextLabel->setText(QStringLiteral("NEXT %1 IN %2 BARS")
                                    .arg(QString::fromStdString(nxt.name))
                                    .arg(barsLeft, 0, 'f', 1));
        }
        else
        {
            fNextLabel->setText(QStringLiteral("FINAL SECTION"));
        }
    }
    else
    {
        fNowLabel->setText(QStringLiteral("NOW —"));
        fNextLabel->setText(QStringLiteral("NEXT —"));
    }

    fEnergyLabel->setText(QStringLiteral("ENERGY %1").arg(static_cast<int>(std::lround(eval.energy))));
    fStrip->setData(fState, fSelectedSection, active, fTempo);
    fCurveWidget->setData(fState, fSelectedSection, playheadSec, songDurationSec, eval);
}

void KernelPanel::ensureSectionExists()
{
    if (fState.sections.empty())
    {
        chost::DirectorSection def;
        def.name = "全曲";
        fState.sections.push_back(def);
        fSelectedSection = 0;
    }
}

void KernelPanel::selectSection(int index)
{
    if (index < 0 || index >= static_cast<int>(fState.sections.size()))
        return;
    fSelectedSection = index;
    updateSectionUi();
    setPlayhead(fPlayhead, fSongDuration, fEval);
}

void KernelPanel::updateSectionUi()
{
    fUpdating = true;
    fEnableBtn->setChecked(fState.enabled);
    fEnableBtn->setText(fState.enabled ? QStringLiteral("KERNEL ON") : QStringLiteral("KERNEL OFF"));
    fFollowBtn->setChecked(fState.followPlayhead);
    fHoldBtn->setChecked(!fState.followPlayhead);
    fBindingsBtn->setText(QStringLiteral("BINDINGS (%1)").arg(fState.bindings.size()));

    if (!fState.sections.empty())
    {
        const int idx = std::clamp(fSelectedSection, 0, static_cast<int>(fState.sections.size()) - 1);
        const chost::DirectorSection& sec = fState.sections[static_cast<size_t>(idx)];
        fNoteTag->setText(QStringLiteral("NOTE %1").arg(idx + 1, 2, 10, QLatin1Char('0')));
        if (!fNoteEdit->hasFocus())
            fNoteEdit->setText(QString::fromStdString(sec.directive));

        for (int i = 0; i < static_cast<int>(chost::DirectorScale::Count); ++i)
            fScaleBtns[static_cast<size_t>(i)]->setChecked(i == static_cast<int>(sec.scaleMode));
        for (int i = 0; i < static_cast<int>(chost::EnergyShape::Count); ++i)
            fShapeBtns[static_cast<size_t>(i)]->setChecked(i == static_cast<int>(sec.energyShape));

        for (int m = 0; m < chost::kMacroCount; ++m)
        {
            const auto& rng = sec.macros[static_cast<size_t>(m)];
            const bool ramped = std::fabs(rng.end - rng.start) > 0.5f;
            MacroRowUi& ui = fMacroUi[static_cast<size_t>(m)];

            int bindCount = 0;
            for (const chost::MacroBinding& b : fState.bindings)
                if (static_cast<int>(b.macro) == m)
                    ++bindCount;
            ui.bindBadge->setText(QStringLiteral("[%1]").arg(bindCount));
            ui.bindBadge->setStyleSheet(bindCount > 0
                                            ? QStringLiteral("color:#FF5252; font-size:9px; border:none;")
                                            : QStringLiteral("color:#626A78; font-size:9px; border:none;"));

            const int sInt = static_cast<int>(std::lround(rng.start));
            const int eInt = static_cast<int>(std::lround(rng.end));
            ui.valLabel->setText(ramped ? QStringLiteral("%1>%2").arg(sInt).arg(eInt) : QString::number(sInt));
            ui.rampBtn->setChecked(ramped);
            ui.endSlider->setVisible(ramped);
            ui.startSlider->setValue(sInt);
            ui.endSlider->setValue(eInt);
        }

        const auto& eRng = sec.macros[static_cast<size_t>(chost::MacroId::Energy)];
        fCurveSummary->setText(QStringLiteral("%1 · %2>%3")
                                   .arg(shapeDisplayName(sec.energyShape))
                                   .arg(static_cast<int>(std::lround(eRng.start)))
                                   .arg(static_cast<int>(std::lround(eRng.end))));
    }
    fUpdating = false;
}

void KernelPanel::commitState(const QString& undoText, const QString& mergeKey)
{
    updateSectionUi();
    fStrip->setData(fState, fSelectedSection, fEval.sectionIndex, fTempo);
    fCurveWidget->setData(fState, fSelectedSection, fPlayhead, fSongDuration, fEval);
    emit directorEdited(fState, undoText, mergeKey);
}

void KernelPanel::openBindingsDialog()
{
    QDialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("Kernel 跨轨宏绑定"));
    dlg.resize(720, 420);
    dlg.setStyleSheet(QStringLiteral(
        "QDialog { background:#0B0D11; color:#DCE2EC; font-family:\"Consolas\",\"Microsoft YaHei UI\",monospace; }"
        "QTableWidget { background:#060709; color:#DCE2EC; gridline-color:#22262E; border:1px solid #22262E; }"
        "QHeaderView::section { background:#13161D; color:#9DA6B5; border:1px solid #22262E; padding:4px; }"
        "QComboBox, QDoubleSpinBox { background:#111419; color:#FFFFFF; border:1px solid #2A303B; padding:3px; }"
        "QPushButton { background:#141820; color:#DCE2EC; border:1px solid #2A303B; padding:4px 10px; }"
        "QPushButton:hover { border-color:#E53935; color:#FFFFFF; }"
    ));

    auto* vbox = new QVBoxLayout(&dlg);
    auto* table = new QTableWidget(0, 6, &dlg);
    table->setHorizontalHeaderLabels({QStringLiteral("宏"), QStringLiteral("轨道"), QStringLiteral("目标类型"),
                                      QStringLiteral("参数 / 总线"), QStringLiteral("范围"), QStringLiteral("反转")});
    table->horizontalHeader()->setStretchLastSection(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    vbox->addWidget(table, 1);

    auto findTrackName = [&](chost::Uid uid) -> QString {
        for (const TrackMeta& tm : fTrackMetas)
            if (tm.uid == uid)
                return tm.name;
        return QStringLiteral("#%1").arg(uid);
    };

    auto reloadTable = [&] {
        table->setRowCount(0);
        for (const chost::MacroBinding& b : fState.bindings)
        {
            const int r = table->rowCount();
            table->insertRow(r);
            table->setItem(r, 0, new QTableWidgetItem(macroDisplayName(b.macro)));
            table->setItem(r, 1, new QTableWidgetItem(findTrackName(b.track)));
            table->setItem(r, 2, new QTableWidgetItem(QString::fromLatin1(chost::targetName(b.target))));
            QString detail = QStringLiteral("Volume");
            if (b.target == chost::BindingTarget::SendLevel)
                detail = QStringLiteral("Send -> ") + findTrackName(b.targetUid);
            else if (b.target == chost::BindingTarget::PluginParam)
                detail = QString::fromStdString(b.paramName);
            table->setItem(r, 3, new QTableWidgetItem(detail));
            table->setItem(r, 4, new QTableWidgetItem(QStringLiteral("%1 .. %2").arg(b.minValue, 0, 'f', 2).arg(b.maxValue, 0, 'f', 2)));
            table->setItem(r, 5, new QTableWidgetItem(b.inverted ? QStringLiteral("YES") : QStringLiteral("NO")));
        }
    };
    reloadTable();

    // Add-binding form
    auto* form = new QHBoxLayout;
    auto* macroBox = new QComboBox(&dlg);
    for (int i = 0; i < chost::kMacroCount; ++i)
        macroBox->addItem(macroDisplayName(static_cast<chost::MacroId>(i)), i);

    auto* trackBox = new QComboBox(&dlg);
    for (int i = 0; i < static_cast<int>(fTrackMetas.size()); ++i)
        trackBox->addItem(fTrackMetas[static_cast<size_t>(i)].name, i);

    auto* targetBox = new QComboBox(&dlg);
    targetBox->addItem(QStringLiteral("轨道音量 (dB)"), static_cast<int>(chost::BindingTarget::TrackVolume));
    targetBox->addItem(QStringLiteral("效果发送 (dB)"), static_cast<int>(chost::BindingTarget::SendLevel));
    targetBox->addItem(QStringLiteral("插件参数"), static_cast<int>(chost::BindingTarget::PluginParam));

    auto* subBox = new QComboBox(&dlg);
    auto* minSpin = new QDoubleSpinBox(&dlg);
    minSpin->setRange(-100000.0, 100000.0);
    minSpin->setDecimals(2);
    minSpin->setValue(-6.0);
    auto* maxSpin = new QDoubleSpinBox(&dlg);
    maxSpin->setRange(-100000.0, 100000.0);
    maxSpin->setDecimals(2);
    maxSpin->setValue(2.0);
    auto* invCheck = new QCheckBox(QStringLiteral("反转"), &dlg);

    auto populateSub = [&] {
        subBox->clear();
        const int ti = trackBox->currentData().toInt();
        if (ti < 0 || ti >= static_cast<int>(fTrackMetas.size()))
            return;
        const TrackMeta& tm = fTrackMetas[static_cast<size_t>(ti)];
        const auto tg = static_cast<chost::BindingTarget>(targetBox->currentData().toInt());
        if (tg == chost::BindingTarget::TrackVolume)
        {
            subBox->addItem(QStringLiteral("Fader Gain (dB)"));
            minSpin->setValue(-6.0);
            maxSpin->setValue(2.0);
        }
        else if (tg == chost::BindingTarget::SendLevel)
        {
            for (int i = 0; i < static_cast<int>(tm.sends.size()); ++i)
                subBox->addItem(tm.sends[static_cast<size_t>(i)].second, i);
            minSpin->setValue(-14.0);
            maxSpin->setValue(4.0);
        }
        else
        {
            for (int pi = 0; pi < static_cast<int>(tm.plugins.size()); ++pi)
            {
                const auto& pm = tm.plugins[static_cast<size_t>(pi)];
                for (int qi = 0; qi < static_cast<int>(pm.params.size()); ++qi)
                {
                    const auto& pr = pm.params[static_cast<size_t>(qi)];
                    subBox->addItem(QStringLiteral("%1 :: %2").arg(pm.name, pr.name), QPoint(pi, qi));
                }
            }
            if (subBox->count() > 0)
            {
                const QPoint idx = subBox->itemData(0).toPoint();
                const auto& pr = tm.plugins[static_cast<size_t>(idx.x())].params[static_cast<size_t>(idx.y())];
                minSpin->setValue(pr.min);
                maxSpin->setValue(pr.max);
            }
        }
    };
    connect(trackBox, &QComboBox::currentIndexChanged, &dlg, populateSub);
    connect(targetBox, &QComboBox::currentIndexChanged, &dlg, populateSub);
    connect(subBox, &QComboBox::currentIndexChanged, &dlg, [&](int sIdx) {
        if (sIdx < 0 || static_cast<chost::BindingTarget>(targetBox->currentData().toInt()) != chost::BindingTarget::PluginParam)
            return;
        const int ti = trackBox->currentData().toInt();
        if (ti < 0 || ti >= static_cast<int>(fTrackMetas.size()))
            return;
        const QPoint pt = subBox->itemData(sIdx).toPoint();
        const auto& pr = fTrackMetas[static_cast<size_t>(ti)].plugins[static_cast<size_t>(pt.x())].params[static_cast<size_t>(pt.y())];
        minSpin->setValue(pr.min);
        maxSpin->setValue(pr.max);
    });
    populateSub();

    form->addWidget(macroBox);
    form->addWidget(trackBox);
    form->addWidget(targetBox);
    form->addWidget(subBox, 1);
    form->addWidget(minSpin);
    form->addWidget(maxSpin);
    form->addWidget(invCheck);
    vbox->addLayout(form);

    auto* btnRow = new QHBoxLayout;
    auto* addBtn = new QPushButton(QStringLiteral("添加绑定"), &dlg);
    auto* delBtn = new QPushButton(QStringLiteral("删除选中"), &dlg);
    auto* clearBtn = new QPushButton(QStringLiteral("清空全部"), &dlg);
    auto* closeBtn = new QPushButton(QStringLiteral("关闭"), &dlg);

    connect(addBtn, &QPushButton::clicked, &dlg, [&] {
        const int ti = trackBox->currentData().toInt();
        if (ti < 0 || ti >= static_cast<int>(fTrackMetas.size()))
            return;
        const TrackMeta& tm = fTrackMetas[static_cast<size_t>(ti)];
        chost::MacroBinding b;
        b.macro = static_cast<chost::MacroId>(macroBox->currentData().toInt());
        b.target = static_cast<chost::BindingTarget>(targetBox->currentData().toInt());
        b.track = tm.uid;
        b.minValue = static_cast<float>(minSpin->value());
        b.maxValue = static_cast<float>(maxSpin->value());
        b.inverted = invCheck->isChecked();
        if (b.target == chost::BindingTarget::SendLevel)
        {
            const int si = subBox->currentData().toInt();
            if (subBox->count() == 0 || si < 0 || si >= static_cast<int>(tm.sends.size()))
                return;
            b.targetUid = tm.sends[static_cast<size_t>(si)].first;
        }
        else if (b.target == chost::BindingTarget::PluginParam)
        {
            if (subBox->count() == 0)
                return;
            const QPoint pt = subBox->currentData().toPoint();
            const auto& pm = tm.plugins[static_cast<size_t>(pt.x())];
            const auto& pr = pm.params[static_cast<size_t>(pt.y())];
            b.targetUid = pm.uid;
            b.paramIndex = pr.index;
            b.paramName = pr.name.toStdString();
            b.baseValue = pr.current;
        }
        fState.bindings.push_back(std::move(b));
        reloadTable();
        commitState(QStringLiteral("添加 Kernel 宏绑定"));
    });
    connect(delBtn, &QPushButton::clicked, &dlg, [&] {
        const int row = table->currentRow();
        if (row >= 0 && row < static_cast<int>(fState.bindings.size()))
        {
            fState.bindings.erase(fState.bindings.begin() + row);
            reloadTable();
            commitState(QStringLiteral("移除 Kernel 宏绑定"));
        }
    });
    connect(clearBtn, &QPushButton::clicked, &dlg, [&] {
        if (!fState.bindings.empty())
        {
            fState.bindings.clear();
            reloadTable();
            commitState(QStringLiteral("清空 Kernel 宏绑定"));
        }
    });
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);

    btnRow->addWidget(addBtn);
    btnRow->addWidget(delBtn);
    btnRow->addWidget(clearBtn);
    btnRow->addStretch();
    btnRow->addWidget(closeBtn);
    vbox->addLayout(btnRow);

    dlg.exec();
}
