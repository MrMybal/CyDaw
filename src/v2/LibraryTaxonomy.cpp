#include "LibraryTaxonomy.h"

#include "Icons.h"
#include "Widgets.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace cydaw::v2::library {

namespace {

using cydaw::base::Text;

// Small ASCII letters, accents dropped (Latin-1), the rest as spaces: words.
std::vector<std::string> wordsOf(const Text& text)
{
    std::vector<std::string> words;
    std::string word;
    const auto length = text.length();
    for (auto index = 0; index < length; ++index) {
        auto c = text[index];
        if (c >= 'A' && c <= 'Z')
            c += 32;
        else if ((c >= 0xc0 && c <= 0xc5) || (c >= 0xe0 && c <= 0xe5))
            c = 'a';
        else if ((c >= 0xc8 && c <= 0xcb) || (c >= 0xe8 && c <= 0xeb))
            c = 'e';
        else if ((c >= 0xcc && c <= 0xcf) || (c >= 0xec && c <= 0xef))
            c = 'i';
        else if ((c >= 0xd2 && c <= 0xd6) || (c >= 0xf2 && c <= 0xf6))
            c = 'o';
        else if ((c >= 0xd9 && c <= 0xdc) || (c >= 0xf9 && c <= 0xfc))
            c = 'u';
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            word += static_cast<char>(c);
            continue;
        }
        if (!word.empty())
            words.push_back(std::move(word));
        word.clear();
    }
    if (!word.empty())
        words.push_back(std::move(word));
    return words;
}

using Table = std::unordered_map<std::string, const char*>;

void put(Table& table, const char* branch, const std::string_view keys)
{
    std::size_t at {};
    while (at < keys.size()) {
        const auto space = std::min(keys.find(' ', at), keys.size());
        if (space > at)
            table.emplace(std::string(keys.substr(at, space - at)), branch);
        at = space + 1;
    }
}

const Table& effectTable()
{
    static const auto table = [] {
        Table made;
        put(made, "dynamics", "compressor comp-pro limiter gate transient-shaper limiter-pro pression multiband-pro velours de-esser "
                              "pompe tranche finition vocal-strip clean-channel drum-punch master-guard "
                              // CyDAW's own chains
                              "studio-polish vocal-focus bass-tightener master-bus studio-compressor ceiling-limiter drum-bus-glue "
                              "gated-punch mastering-chain");
        put(made, "eq", "lowpass highpass dc-blocker eq eq-band multimode-filter auto-filter eq-three eq-pro filter-pro dynamic-filter "
                        "peigne auto-wah precision-eq auto-filter-sweep telephone");
        put(made, "space", "delay reverb ping-pong reverb-pro echo-bande halo reverb-rack echo-space wide-echo dark-room reverb-send "
                           "delay-space parallel-ambience rhythmic-echo cascade-echo tape-echo chamber-reverb slapback-delay dub-echo "
                           "plate-reverb room-ambience");
        put(made, "saturation", "drive hard-clip bitcrusher amp-sim cab-sim mic-sim fournaise patine warm-drive parallel-drive "
                                "warm-channel lofi-crusher band-saturator");
        put(made, "creative", "chorus flanger phaser tremolo-pan vocoder harmonie justesse empreinte givre grains saccade boucleur "
                              "decaleur anneau rotor resonateurs corps tremolo auto-pan lfo-tremolo chorus-sweep");
        put(made, "midi", "note-filter midi-transpose velocity-map arpege accords gamme echo-notes alea duree sequenceur roulement "
                          "arp-motion note-shaper octave-up bass-zone midi-monitor");
        put(made, "containers", "fx-chain fx-layer fx-selector mid-side-split stereo-split multiband-2 multiband-3 xy-fx replacer");
        put(made, "utility", "gain stereo-width gain-pan mono-to-stereo stereo-to-mono utilitaire stereo-finisher mono-focus "
                             "stereo-widener spectrum oscilloscope level-meter spectrometer sonometre tuner stereoscope scope-suite "
                             "spectrometer-analyzer");
        put(made, "modulators", "mod-lfo mod-steps mod-random mod-adsr mod-note mod-expression mod-macro mod-button mod-math "
                                "mod-follower");
        // Bricks of a graph: of use in the graph editor and the workshop.
        put(made, "technical", "voice-allocator poly-oscillator envelope voice-filter poly-synth audio-sum mixer-4 oscillator noise "
                               "wavetable string sound-model value-display envelope-follower lfo unipolar-lfo audio-follower lfo-core "
                               "macro control-math map-range transport-reader transport-tempo transport-beat transport-playing");
        return made;
    }();
    return table;
}

const Table& instrumentTable()
{
    static const auto table = [] {
        Table made;
        put(made, "synths", "ambre-synth prism-synth colosse-synth nebuleuse-synth mosaique-synth bronze-synth alliage-synth "
                            "saphir-synth opale-synth onyx-synth jade-synth derive-synth argile-synth quartz-synth tirette-synth "
                            "external-synth poly-sine poly-pluck poly-pad poly-lead poly-keys poly-bass electric-organ ambient-glass percussive-bell");
        put(made, "drums", "batterie kick-synth silex-synth drum-rack");
        put(made, "samplers", "sampler simple-sampler-instrument nuee-instrument sound-model-synth instrument-layer "
                              "instrument-selector");
        return made;
    }();
    return table;
}

// What the words of an instrument's preset say it is; the last word that says
// something decides ("Sub Kick Bass" is a bass, "Bell Pad" a pad).
const Table& soundWords()
{
    static const auto table = [] {
        Table made;
        put(made, "fx", "sfx riser downlifter uplifter impact siren zap laser sweep explosion rain storm wind winds noise glitch");
        put(made, "drums", "kit kick kicks snare tom toms hat clap percussion timpani drum drums membrane beats");
        put(made, "bass", "bass basses sub reese growl growler growling wobble acid 808 squelchy upright");
        put(made, "arp", "arp arps arpeggio sequence sequenced seq gate sixteenths polyrhythmic random rhythm pulsing trance ostinato");
        put(made, "bell", "bell bells chime chimes marimba vibes vibraphone glockenspiel glock kalimba gamelan gong bowl steel xylophone "
                          "celesta carillon crystal crystals crotales mallets mallet woodblock glass porcelain block cowbell");
        put(made, "keys", "piano keys key organ clav clavinet clavi tine tines reed reeds rhodes electric harpsichord drawbar drawbars "
                          "leslie accordion cathedral gospel stage suitcase ballad harmonium pipe pipes box");
        put(made, "ensemble", "strings string cello violin viola brass trumpet horn horns trombone flute clarinet oboe choir choirs voice "
                              "voices vocal vowel vowels ensemble orchestra formant talking sax saxophone bowed");
        put(made, "pluck", "pluck plucked plucks harp guitar koto sitar lute staccato");
        put(made, "lead", "lead leads supersaw solo sync scream screaming whistle hook");
        put(made, "pad", "pad pads drone drones atmosphere ambient cloud clouds dawn abyss nebula texture evolving swell sea shadow ghost "
                         "aurora lights memories longwave constellation space haze bed shimmer rumble dust");
        put(made, "synth", "stab stabs chord chords unison");
        // CyDAW's own instrument patches, by their key.
        return made;
    }();
    return table;
}

const Table& patchTable()
{
    static const auto table = [] {
        Table made;
        put(made, "synth", "poly-graph-synth table-synth");
        put(made, "pad", "generator-drone noise-atmosphere synth-pad glass-atmosphere table-drone");
        put(made, "lead", "synth-lead spectral-lead");
        put(made, "bass", "synth-bass");
        put(made, "pluck", "synth-pluck");
        put(made, "keys", "synth-keys stage-organ string-keys felt-grand");
        put(made, "bell", "bell-tines");
        put(made, "arp", "arpeggiated-pluck");
        put(made, "ensemble", "bowed-string");
        return made;
    }();
    return table;
}

const char* lookedUp(const Table& table, const std::string& key)
{
    const auto found = table.find(key);
    return found != table.end() ? found->second : nullptr;
}

} // namespace

const char* kindKey(const Kind kind)
{
    switch (kind) {
    case Kind::sound: return "sound";
    case Kind::instrument: return "instrument";
    case Kind::preset: return "preset";
    case Kind::effect: return "effect";
    case Kind::model: return "model";
    case Kind::project: return "project";
    case Kind::bank: return "bank";
    }
    return "";
}

bool kindFromKey(const Text& key, Kind& kind)
{
    for (auto index = 0; index < kindCount; ++index)
        if (key == kindKey(static_cast<Kind>(index))) {
            kind = static_cast<Kind>(index);
            return true;
        }
    return false;
}

Text kindTitle(const Kind kind)
{
    switch (kind) {
    case Kind::sound: return ui::Ls("Sons", "Sounds");
    case Kind::instrument: return ui::Ls("Instruments", "Instruments");
    case Kind::preset: return ui::Ls("Pr\xc3\xa9r\xc3\xa9glages", "Presets");
    case Kind::effect: return ui::Ls("Effets", "Effects");
    case Kind::model: return ui::Ls("Mod\xc3\xa8les de sons", "Sound models");
    case Kind::project: return ui::Ls("Projets mod\xc3\xa8les", "Template projects");
    case Kind::bank: return ui::Ls("Banques de sons", "Sound banks");
    }
    return {};
}

const char* kindIcon(const Kind kind)
{
    switch (kind) {
    case Kind::sound: return icon::audio;
    case Kind::instrument: return icon::keyboard;
    case Kind::preset: return icon::presets;
    case Kind::effect: return icon::equalizer;
    case Kind::model: return icon::modulation;
    case Kind::project: return icon::grid;
    case Kind::bank: return icon::library;
    }
    return "";
}

const std::vector<Branch>& branches(const Kind kind)
{
    static const std::vector<Branch> none;
    static const std::vector<Branch> instruments {
        { "synths", "Synth\xc3\xa9tiseurs", "Synthesizers", 0 },
        { "keys", "Pianos et claviers", "Pianos and keys", 0 },
        { "strings", "Cordes", "Strings", 0 },
        { "winds", "Vents", "Winds", 0 },
        { "plucked", "Guitares et basses", "Guitars and basses", 0 },
        { "mallets", "Percussions m\xc3\xa9lodiques", "Tuned percussion", 0 },
        { "drums", "Batteries", "Drums", 0 },
        { "world", "Du monde et voix", "World and voices", 0 },
        { "samplers", "\xc3\x89" "chantillonneurs et assemblages", "Samplers and layers", 0 },
        { "mine", "Mes instruments", "My instruments", 1 },
        { "plugins", "Plug-ins", "Plug-ins", 1 },
    };
    static const std::vector<Branch> effects {
        { "dynamics", "Dynamique", "Dynamics", 0 },
        { "eq", "Filtre et EQ", "Filter and EQ", 0 },
        { "space", "Espace", "Space", 0 },
        { "saturation", "Saturation et amplis", "Saturation and amps", 0 },
        { "creative", "Modulation et cr\xc3\xa9" "ation", "Modulation and creative", 0 },
        { "utility", "Mesure et utilitaires", "Meters and utilities", 0 },
        { "midi", "MIDI", "MIDI", 1 },
        { "containers", "Conteneurs", "Containers", 1 },
        { "modulators", "Modulateurs", "Modulators", 1 },
        { "mine", "Mes p\xc3\xa9riph\xc3\xa9riques", "My devices", 2 },
        { "plugins", "Plug-ins", "Plug-ins", 2 },
        { "technical", "Briques techniques", "Technical bricks", 3 },
    };
    static const std::vector<Branch> presets {
        { "bass", "Basses", "Basses", 0 },
        { "lead", "Leads", "Leads", 0 },
        { "pad", "Nappes et ambiances", "Pads and atmospheres", 0 },
        { "keys", "Claviers", "Keys", 0 },
        { "pluck", "Plucks et cordes pinc\xc3\xa9" "es", "Plucks", 0 },
        { "bell", "Cloches et lames", "Bells and mallets", 0 },
        { "ensemble", "Cordes, vents et voix", "Strings, winds and voices", 0 },
        { "arp", "Arp\xc3\xa8ges et s\xc3\xa9quences", "Arpeggios and sequences", 0 },
        { "drums", "Batterie", "Drums", 0 },
        { "fx", "Bruitages", "Sound effects", 0 },
        { "synth", "Autres synth\xc3\xa9s", "Other synths", 0 },
        { "dynamics", "Dynamique", "Dynamics", 1 },
        { "eq", "Filtre et EQ", "Filter and EQ", 1 },
        { "space", "Espace", "Space", 1 },
        { "saturation", "Saturation et amplis", "Saturation and amps", 1 },
        { "creative", "Modulation et cr\xc3\xa9" "ation", "Modulation and creative", 1 },
        { "utility", "Mesure et utilitaires", "Meters and utilities", 1 },
        { "midi", "MIDI", "MIDI", 1 },
        { "containers", "Conteneurs", "Containers", 1 },
        { "modulators", "Modulateurs", "Modulators", 1 },
        { "technical", "Briques techniques", "Technical bricks", 1 },
        { "chains", "Mes cha\xc3\xaenes", "My chains", 2 },
    };
    static const std::vector<Branch> models {
        { "keys", "Pianos et claviers", "Pianos and keys", 0 },
        { "strings", "Cordes", "Strings", 0 },
        { "winds", "Vents", "Winds", 0 },
        { "plucked", "Guitares et basses", "Guitars and basses", 0 },
        { "mallets", "Percussions m\xc3\xa9lodiques", "Tuned percussion", 0 },
        { "drums", "Batteries", "Drums", 0 },
        { "world", "Du monde et voix", "World and voices", 0 },
        { "synths", "Synth\xc3\xa9tiseurs", "Synthesizers", 0 },
        { "mine", "Mes mod\xc3\xa8les", "My models", 1 },
    };
    static const std::vector<Branch> projects {
        { "studio", "Studio", "Studio", 0 },
        { "foundry", "Fonderie", "Foundry", 0 },
        { "cinema", "Cin\xc3\xa9ma", "Cinema", 0 },
        { "dj", "Mix DJ", "DJ mix", 0 },
    };
    static const std::vector<Branch> banks {
        { "here", "Install\xc3\xa9" "es", "Installed", 0 },
        { "partial", "Incompl\xc3\xa8tes", "Incomplete", 0 },
        { "absent", "Non install\xc3\xa9" "es", "Not installed", 0 },
    };
    switch (kind) {
    case Kind::instrument: return instruments;
    case Kind::effect: return effects;
    case Kind::preset: return presets;
    case Kind::model: return models;
    case Kind::project: return projects;
    case Kind::bank: return banks;
    default: return none;
    }
}

Text branchTitle(const Kind kind, const Text& key)
{
    for (const auto& branch : branches(kind))
        if (key == branch.key)
            return ui::Ls(branch.french, branch.english);
    return key;
}

Text effectBranch(const Text& deviceKey, const Text& input, const Text& output)
{
    const auto key = deviceKey.toStdString();
    if (const auto* branch = lookedUp(effectTable(), key))
        return branch;
    if (key.starts_with("mod-"))
        return "modulators";
    if (key.starts_with("value-") || key.starts_with("logic-") || key.starts_with("transport-") || output == "control")
        return "technical";
    if (input == "midi" && output == "midi")
        return "midi";
    if (input != "audio" || output != "audio")
        return "technical";
    return "creative";
}

Text instrumentBranch(const Text& deviceKey)
{
    if (const auto* branch = lookedUp(instrumentTable(), deviceKey.toStdString()))
        return branch;
    return "synths";
}

Text factoryBranch(const Text& category)
{
    static const auto table = [] {
        Table made;
        put(made, "keys", "pianos electric-pianos harpsichords organs");
        put(made, "strings", "strings string-sections harps");
        put(made, "winds", "brass woodwinds");
        put(made, "plucked", "guitars basses");
        put(made, "mallets", "mallets");
        put(made, "drums", "drums electro-drums");
        put(made, "world", "folk voices");
        put(made, "synths", "synths");
        return made;
    }();
    const auto* branch = lookedUp(table, category.toStdString());
    return branch != nullptr ? branch : "world";
}

bool playsNotes(const Text& deviceKey)
{
    const auto key = deviceKey.toStdString();
    return instrumentTable().contains(key) || patchTable().contains(key) || deviceKey.endsWith("-instrument");
}

Text presetBranch(const Text& deviceKey, const Text& name)
{
    const auto key = deviceKey.toStdString();
    if (const auto* patch = lookedUp(patchTable(), key))
        return patch;
    if (!playsNotes(deviceKey))
        return effectBranch(deviceKey);
    const auto words = wordsOf(name);
    if (std::find(words.begin(), words.end(), "sfx") != words.end())
        return "fx";
    if (instrumentBranch(deviceKey) == "drums")
        return "drums";
    // An electric piano's and an organ's are keys, whatever their style.
    if (key == "jade-synth" || key == "tirette-synth" || key == "electric-organ")
        return std::find(words.begin(), words.end(), "bass") != words.end() ? "bass" : "keys";
    for (auto word = words.rbegin(); word != words.rend(); ++word)
        if (const auto* branch = lookedUp(soundWords(), *word))
            return branch;
    static const auto byDevice = [] {
        Table made;
        put(made, "pad", "nebuleuse-synth poly-pad ambient-glass");
        put(made, "bell", "bronze-synth percussive-bell");
        put(made, "bass", "poly-bass");
        put(made, "lead", "poly-lead");
        put(made, "keys", "poly-keys");
        put(made, "pluck", "poly-pluck");
        return made;
    }();
    const auto* branch = lookedUp(byDevice, key);
    return branch != nullptr ? branch : "synth";
}

Text readableName(const Text& name)
{
    const auto length = name.length();
    for (auto index = 0; index < length; ++index) {
        const auto c = name[index];
        if ((c >= 'a' && c <= 'z') || (c >= 0xdf && c <= 0xff && c != 0xf7))
            return name;
    }
    static const std::unordered_set<std::string> kept { "EQ", "LFO", "MIDI", "ADSR", "FX", "XY", "DC", "XOR", "FM", "UI", "3" };
    // A logic brick is named AND; "CABINET AND MIC" only has the word in it.
    if (name == "AND" || name == "OR" || name == "NOT")
        return name;
    Text made;
    Text word;
    const auto flush = [&] {
        if (word.isEmpty())
            return;
        if (kept.contains(word.toStdString())) {
            made << word;
        } else if (made.isNotEmpty() && (word == "AND" || word == "OR")) {
            made << word.toLowerCase();
        } else {
            for (auto index = 0; index < word.length(); ++index) {
                auto c = word[index];
                if (index > 0 && ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7)))
                    c += 32;
                made << Text::charToString(c);
            }
        }
        word.clear();
    };
    for (auto index = 0; index < length; ++index) {
        const auto c = name[index];
        const auto letter = (c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7) || (c >= '0' && c <= '9');
        if (letter) {
            word << Text::charToString(c);
            continue;
        }
        flush();
        made << Text::charToString(c);
    }
    flush();
    return made;
}

} // namespace cydaw::v2::library
