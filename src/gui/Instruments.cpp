#include "Instruments.h"

#include "Resources.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QStringList>

#include <algorithm>

namespace instruments {

const std::vector<Role>& roles()
{
    static const std::vector<Role> all{
        {QStringLiteral("lead"), QStringLiteral("主唱旋律")},   {QStringLiteral("vocals"), QStringLiteral("人声旋律")},
        {QStringLiteral("backing"), QStringLiteral("和声")},     {QStringLiteral("bass"), QStringLiteral("贝斯")},
        {QStringLiteral("guitar"), QStringLiteral("吉他")},      {QStringLiteral("piano"), QStringLiteral("钢琴")},
        {QStringLiteral("other"), QStringLiteral("其他乐器")},   {QStringLiteral("drums"), QStringLiteral("鼓")},
        {QStringLiteral("default"), QStringLiteral("其余 MIDI 轨")},
    };
    return all;
}

QString keyFor(const QString& role)
{
    static const QStringList drumParts{QStringLiteral("drums"), QStringLiteral("kick"), QStringLiteral("snare"), QStringLiteral("toms"),
                                       QStringLiteral("hh"), QStringLiteral("ride"), QStringLiteral("crash")};
    if (drumParts.contains(role))
        return QStringLiteral("drums");
    for (const Role& r : roles())
        if (r.key == role)
            return role;
    return QStringLiteral("default");
}

QString roleName(const QString& key)
{
    for (const Role& r : roles())
        if (r.key == key)
            return r.name;
    return key;
}

static QString settingsKey(const QString& key, const char* field)
{
    return QStringLiteral("instruments/%1/%2").arg(key, QLatin1String(field));
}

Choice stored(const QString& key)
{
    const QSettings settings;
    Choice c;
    c.spec = settings.value(settingsKey(key, "spec")).toString();
    c.name = settings.value(settingsKey(key, "name")).toString();
    c.state = settings.value(settingsKey(key, "state")).toString();
    if (!c.state.isEmpty() && !QFile::exists(c.state))
        c.state.clear();
    return c;
}

Choice choiceFor(const QString& role)
{
    Choice c = stored(keyFor(role));
    if (c.spec.isEmpty())
        c = stored(QStringLiteral("default"));
    if (c.spec.isEmpty())
        c = Choice{bundledSpec(), QStringLiteral("TimGM6mb"), {}};
    return c;
}

void store(const QString& key, const Choice& choice)
{
    QSettings settings;
    settings.setValue(settingsKey(key, "spec"), choice.spec);
    settings.setValue(settingsKey(key, "name"), choice.name);
    settings.setValue(settingsKey(key, "state"), choice.state);
}

void clear(const QString& key)
{
    QSettings().remove(QStringLiteral("instruments/") + key);
}

QString statePath(const QString& key)
{
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/instruments");
    QDir().mkpath(folder);
    return QDir(folder).filePath(key + QStringLiteral(".carxs"));
}

QString bundledSpec()
{
    return resources::defaultInstrumentSpec();
}

bool isEmptySampler(const QString& name)
{
    static const QStringList samplers{QStringLiteral("kontakt"), QStringLiteral("halion"), QStringLiteral("uvi workstation"),
                                      QStringLiteral("falcon"), QStringLiteral("sine player"), QStringLiteral("decent sampler"),
                                      QStringLiteral("sforzando"), QStringLiteral("sitala"), QStringLiteral("komplete kontrol")};
    const QString n = name.toLower();
    for (const QString& s : samplers)
        if (n.contains(s))
            return true;
    return false;
}

bool isEffectShell(const chost::PluginEntry& entry)
{
    QString path = QString::fromStdString(entry.spec).section(QLatin1Char(':'), 1);
    const int hash = path.lastIndexOf(QLatin1Char('#'));
    if (hash >= 0)
        path.truncate(hash);
    const QString base = QFileInfo(path).completeBaseName();
    return base.startsWith(QLatin1String("FX-"), Qt::CaseInsensitive)
           || base.startsWith(QLatin1String("FX_"), Qt::CaseInsensitive)
           || base.endsWith(QLatin1String("-FX"), Qt::CaseInsensitive)
           || base.endsWith(QLatin1String("_FX"), Qt::CaseInsensitive)
           || base.endsWith(QLatin1String(" FX"), Qt::CaseInsensitive);
}

bool isInstrumentPlugin(const chost::PluginEntry& entry)
{
    return entry.isSynth && !isEffectShell(entry);
}

static int formatRank(const std::string& format)
{
    if (format == "VST3") return 4;
    if (format == "SFZ")  return 3;
    if (format == "LV2")  return 3;
    if (format == "SF2")  return 2;
    if (format == "VST2") return 1;
    return 0;
}

std::map<QString, chost::PluginEntry> autoMatch(const std::vector<chost::PluginEntry>& plugins)
{
    // best first: a dedicated product beats a plugin that merely has the word in its name
    static const std::vector<std::pair<QString, QStringList>> wanted{
        {QStringLiteral("drums"), {QStringLiteral("superior drummer"), QStringLiteral("ezdrummer"), QStringLiteral("groove agent"),
                                   QStringLiteral("addictive drums"), QStringLiteral("steven slate drums"), QStringLiteral("ssd5"),
                                   QStringLiteral("bfd"), QStringLiteral("getgood"), QStringLiteral("ggd"), QStringLiteral("mt power"),
                                   QStringLiteral("studio drummer"), QStringLiteral("battery"), QStringLiteral("sm drums"),
                                   QStringLiteral("drum")}},
        {QStringLiteral("bass"), {QStringLiteral("trilian"), QStringLiteral("modo bass"), QStringLiteral("ample bass"), QStringLiteral("ezbass"),
                                  QStringLiteral("scarbee"), QStringLiteral("bass")}},
        {QStringLiteral("piano"), {QStringLiteral("keyscape"), QStringLiteral("ezkeys"), QStringLiteral("pianoteq"), QStringLiteral("ivory"),
                                   QStringLiteral("noire"), QStringLiteral("grandeur"), QStringLiteral("addictive keys"),
                                   QStringLiteral("meta piano"), QStringLiteral("salamander"), QStringLiteral("piano")}},
        {QStringLiteral("guitar"), {QStringLiteral("ample guitar"), QStringLiteral("electri6ity"), QStringLiteral("shreddage"),
                                    QStringLiteral("strum"), QStringLiteral("meta steel guitar"), QStringLiteral("meta nylon guitar"),
                                    QStringLiteral("guitar")}},
        {QStringLiteral("other"), {QStringLiteral("vsco"), QStringLiteral("orchestra"), QStringLiteral("strings"),
                                   QStringLiteral("halion sonic"), QStringLiteral("omnisphere"), QStringLiteral("erhu"),
                                   QStringLiteral("guzheng")}},
        {QStringLiteral("lead"), {QStringLiteral("omnisphere"), QStringLiteral("serum"), QStringLiteral("vital"), QStringLiteral("twin 3"),
                                  QStringLiteral("twin 2"), QStringLiteral("halion sonic"), QStringLiteral("retrologue"),
                                  QStringLiteral("padshop"), QStringLiteral("sylenth"), QStringLiteral("spire"), QStringLiteral("pigments"),
                                  QStringLiteral("massive"), QStringLiteral("diva"), QStringLiteral("nexus")}},
        {QStringLiteral("backing"), {QStringLiteral("omnisphere"), QStringLiteral("padshop"), QStringLiteral("halion sonic"),
                                     QStringLiteral("nexus"), QStringLiteral("pigments"), QStringLiteral("serum"),
                                     QStringLiteral("vital"), QStringLiteral("twin 3")}},
    };
    std::map<QString, chost::PluginEntry> out;
    for (const auto& [key, words] : wanted)
    {
        for (const QString& word : words)
        {
            const chost::PluginEntry* best = nullptr;
            int bestRank = -1;
            for (const chost::PluginEntry& e : plugins)
            {
                const QString name = QString::fromStdString(e.name);
                if (!isInstrumentPlugin(e) || isEmptySampler(name) || !name.toLower().contains(word))
                    continue;
                const int rank = formatRank(e.format);
                if (rank > bestRank)
                {
                    best = &e;
                    bestRank = rank;
                }
            }
            if (best != nullptr)
            {
                out[key] = *best;
                break;
            }
        }
    }
    // the melody of a sung part plays well on the lead sound too
    if (out.count(QStringLiteral("lead")) != 0)
        out[QStringLiteral("vocals")] = out[QStringLiteral("lead")];
    return out;
}

} // namespace instruments
