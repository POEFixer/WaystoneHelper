#include "WaystonePlugin.h"      // PluginSDK.h
#include "lang_en.generated.h"   // the embedded English: once per DLL, after PluginSDK.h

#include "game/WaystoneDataEmbedded.h"
#include "ui/Overlay.h"
#include "ui/OverlayHotkey.h"

#include "../../../POEFixer/core/FileIO.h"
#include "../../../POEFixer/plugin_sdk/PluginUi.h"

#include <imgui.h>

// Plugin info: the host checks it before CreatePlugin; the publish tool reads it.
POEFIXER_PLUGIN_INFO(
    "WaystoneHelper",
    "Waystone Helper",
    "1.5.0",
    "Omer Faruk ARPA, POEFixer",
    "Marks waystones in your inventory and stash with affix-count, map-stat and affix-group badges, coloured borders by your own rules, and a hover breakdown.")

#include <algorithm>
#include <cstdio>
#include <string>

using WaystoneHelper::Score;

namespace {
constexpr int kRescoreIntervalMs = 50;   // settings edits redraw at this pace at most
constexpr auto kLoadRetryEvery = std::chrono::seconds(2);   // a settings file that could not be read
constexpr int kLoadRetries = 15;

// The score's words in the program language (Words::translate).
std::string TranslateWords(const char* key, WaystoneHelper::Words::Args args) {
    return PluginSDK::I18n::TrF(key, args);
}
}

void WaystonePlugin::BindImGui() const {
    if (ctx()->ImGuiContext) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
}

void WaystonePlugin::OnEnable(bool) {
    if (!HostCompatible()) {
        ctx()->Log.Error("Waystone Helper: this Fixer version is too old for the plugin; update Fixer.");
        return;
    }
    BindImGui();
    m_worker.Stop();   // it reads m_data, which is loaded again below

    m_settings = WaystoneHelperConfig::Settings{};
    WaystoneHelperConfig::LoadResult loadResult = WaystoneHelperConfig::LoadResult::Missing;
    m_settingsNote = m_settings.Load(DirectoryPath(), &loadResult, &m_settingsNoteKind);
    m_loaded = true;
    AdoptLoaded(loadResult);
    m_loadRetriesLeft = loadResult == WaystoneHelperConfig::LoadResult::Unreadable ? kLoadRetries : 0;
    m_loadRetryAt = Clock::now() + kLoadRetryEvery;

    std::string text;
    text.reserve(WaystoneHelper::Embedded::kWaystoneDataSize);
    for (std::size_t i = 0; i < WaystoneHelper::Embedded::kWaystoneDataChunkCount; ++i)
        text += WaystoneHelper::Embedded::kWaystoneDataChunks[i];
    m_data.LoadFromText(text);
    m_words.translate = &TranslateWords;
    m_textRevision = PluginSDK::I18n::Revision();

    PushOptions();
    ResetScanState(true);
    m_overlayHidden = false;
    m_toggleWasDown = false;
    m_areaCounter = ctx()->Game.GetAreaChangeCounter();
    m_worker.Start(ctx());
}

// After Settings::Load: what may be written, and the note for the log.
void WaystonePlugin::AdoptLoaded(WaystoneHelperConfig::LoadResult result) {
    m_writeBlocked = result == WaystoneHelperConfig::LoadResult::Unreadable ||
                     result == WaystoneHelperConfig::LoadResult::Unparsable;
    // Write a migrated file back once; an unusable file stays as it is.
    m_dirty = !m_settingsNote.empty() && !m_writeBlocked;
    if (m_writeBlocked) ctx()->Log.Warn(("Waystone Helper: " + m_settingsNote).c_str());
    else if (!m_settingsNote.empty()) ctx()->Log.Info(("Waystone Helper: " + m_settingsNote).c_str());
}

// A settings file that was locked at the start (a backup, an antivirus scan) is read again
// a few times, as long as the player has changed nothing.
void WaystonePlugin::RetryUnreadSettings() {
    if (m_loadRetriesLeft <= 0) return;
    const auto now = Clock::now();
    if (now < m_loadRetryAt) return;
    m_loadRetryAt = now + kLoadRetryEvery;
    --m_loadRetriesLeft;
    WaystoneHelperConfig::Settings again;
    WaystoneHelperConfig::LoadResult result = WaystoneHelperConfig::LoadResult::Missing;
    WaystoneHelperConfig::LoadNote kind = WaystoneHelperConfig::LoadNote::None;
    std::string note = again.Load(DirectoryPath(), &result, &kind);
    if (result == WaystoneHelperConfig::LoadResult::Unreadable) {
        if (m_loadRetriesLeft == 0)
            ctx()->Log.Warn("Waystone Helper: settings.json is still unreadable; it is replaced only if you change a "
                            "setting (it is kept as settings.json.unreadable then).");
        return;
    }
    m_loadRetriesLeft = 0;
    // Stat keys the calibrator found meanwhile are of this session's game: they stay.
    if (m_settings.statAggregateKeys != WaystoneHelperConfig::StatAggregateKeys{})
        again.statAggregateKeys = m_settings.statAggregateKeys;
    m_settings = std::move(again);
    m_settingsNote = std::move(note);
    m_settingsNoteKind = kind;
    if (result == WaystoneHelperConfig::LoadResult::Loaded)
        ctx()->Log.Info("Waystone Helper: settings.json read on a later attempt.");
    AdoptLoaded(result);
    ++m_settingsGeneration;
    PushOptions();
    ResetScanState(true);
}

void WaystonePlugin::OnDisable() {
    // The host calls SaveSettings() right before this.
    m_worker.Stop();
    ResetScanState(true);
}

void WaystonePlugin::SaveSettings() {
    if (m_loaded) Save();
}

void WaystonePlugin::Save() {
    m_dirty = false;   // no retry every frame: the next edit or the host's save each minute tries again
    if (m_writeBlocked) return;   // nothing the player chose yet: leave the unreadable file alone
    if (!m_settings.Save(DirectoryPath())) ctx()->Log.Warn("Waystone Helper: could not write config/settings.json");
}

// What the worker needs from the settings; cheap, sent on every change.
void WaystonePlugin::PushOptions() {
    WaystoneHelper::WaystoneWorker::Options o;
    o.scan.readMods = m_settings.readMods;
    o.scan.statAggregateKeys = m_settings.statAggregateKeys;
    o.scanIntervalMs = m_settings.scanIntervalMs;
    m_worker.SetOptions(o);
}

// Drops what is shown and tells the worker to drop its cached reads; its next
// scan runs at once in the new epoch, and older frames are ignored.
void WaystonePlugin::ResetScanState(bool resetCalibration) {
    m_shown.clear();
    m_scores.clear();
    m_lastStats = {};
    if (resetCalibration) m_calibration.reset();
    m_worker.Reset(++m_scanEpoch, resetCalibration);
}

// A display edit only re-scores the waystones already found (no new scan, so a
// slider drag does not scan every frame); a detection change re-reads them. Only an
// edit by the player lifts the write block of an unreadable settings file.
void WaystonePlugin::SettingsChanged(bool rereadItems, bool byPlayer) {
    ++m_settingsGeneration;
    m_dirty = true;
    if (byPlayer) {
        m_writeBlocked = false;
        m_loadRetriesLeft = 0;   // the player's choice wins over a later read of the file
    }
    PushOptions();
    if (rereadItems) ResetScanState(true);
}

void WaystonePlugin::Rescore() {
    for (auto& s : m_shown) {
        ScoreMemo& memo = m_scores[s.address];
        if (memo.score && memo.settingsGeneration == m_settingsGeneration &&
            memo.parsedGeneration == s.parsed->generation)
            continue;
        memo.parsedGeneration = s.parsed->generation;
        memo.settingsGeneration = m_settingsGeneration;
        memo.score =
            std::make_shared<const Score>(WaystoneHelper::Evaluate(m_settings, m_data, *s.parsed, s.name, m_words));
        s.score = memo.score;
    }
    m_scoredGeneration = m_settingsGeneration;
}

void WaystonePlugin::DrawUI() {
    if (!m_loaded || !ctx()->ImGuiContext) return;
    BindImGui();
    RetryUnreadSettings();

    // The breakdown texts are built in the program language: re-score after a switch.
    const std::uint64_t textRevision = PluginSDK::I18n::Revision();
    if (textRevision != m_textRevision) {
        m_textRevision = textRevision;
        ++m_settingsGeneration;
    }

    const ImGuiIO& io = ImGui::GetIO();
    // The worker scans only while this heartbeat says so; every early return idles it.
    auto idle = [&] { m_worker.Heartbeat(false, io.DisplaySize.x, io.DisplaySize.y, 0); };

    if (!ctx()->Game.IsInGame()) {
        if (!m_shown.empty()) m_shown.clear();
        idle();
        return;
    }
    // Item addresses do not survive an area change.
    const std::uint64_t area = ctx()->Game.GetAreaChangeCounter();
    if (area != m_areaCounter) {
        m_areaCounter = area;
        ResetScanState(false);
    }
    if (!ctx()->Game.IsForeground()) {
        idle();
        return;
    }

    PollOverlayHotkey();
    if (m_overlayHidden) {
        idle();
        return;
    }

    // Hover only counts over the game, not over a Fixer window.
    const bool mouseOverGame = !io.WantCaptureMouse;
    const ImVec2 mouse = io.MousePos;
    const Shown* hovered = mouseOverGame ? FindHovered(mouse.x, mouse.y) : nullptr;
    // The hovered waystone is re-read every scan, so currency used on it shows at once.
    m_worker.Heartbeat(true, io.DisplaySize.x, io.DisplaySize.y, hovered ? hovered->address : 0);

    // Take the worker's newest scan (it reads the game; this thread only scores and draws).
    const auto now = Clock::now();
    const auto frame = m_worker.Latest();
    if (frame && frame->seq != m_frameSeq && frame->epoch == m_scanEpoch) {
        AdoptFrame(*frame);
        hovered = mouseOverGame ? FindHovered(mouse.x, mouse.y) : nullptr;
    } else if (m_scoredGeneration != m_settingsGeneration &&
               std::chrono::duration_cast<std::chrono::milliseconds>(now - m_lastRescore).count() >= kRescoreIntervalMs) {
        m_lastRescore = now;
        Rescore();
    }
    if (hovered) {
        m_lastHoveredAddress = hovered->address;
        m_lastHoveredName = hovered->name;
    }
    if (m_shown.empty()) return;

    // Under the Fixer menu while it is open, over the game otherwise.
    ImDrawList* dl = ctx()->Game.IsMenuVisible() ? ImGui::GetBackgroundDrawList() : ImGui::GetForegroundDrawList();
    for (const auto& s : m_shown) {
        if (!s.score->matched) continue;
        if (m_settings.hideWhenHovered && hovered && s.address == hovered->address) continue;
        WaystoneHelper::Overlay::DrawWaystone(dl, s.rect, *s.score, m_settings);
    }
    if (m_settings.showHoverBreakdown && hovered && WaystoneHelper::WorthBreakdown(*hovered->score))
        WaystoneHelper::Overlay::DrawBreakdown(dl, hovered->rect, *hovered->score);
}

void WaystonePlugin::AdoptFrame(const WaystoneHelper::ScanFrame& frame) {
    m_frameSeq = frame.seq;
    m_lastStats = frame.stats;
    m_scanMsAvg = frame.avgMs;
    m_calibration = frame.calibration;
    const auto& visible = frame.visible;

    // Scores are kept per item while neither its mods nor the settings changed.
    std::unordered_map<std::uintptr_t, ScoreMemo> scores;
    scores.reserve(visible.size());
    std::vector<Shown> shown;
    shown.reserve(visible.size());
    for (const auto& v : visible) {
        ScoreMemo memo;
        auto it = m_scores.find(v.address);
        if (it != m_scores.end() && it->second.parsedGeneration == v.parsed->generation &&
            it->second.settingsGeneration == m_settingsGeneration) {
            memo = it->second;
        } else {
            memo.parsedGeneration = v.parsed->generation;
            memo.settingsGeneration = m_settingsGeneration;
            memo.score =
                std::make_shared<const Score>(WaystoneHelper::Evaluate(m_settings, m_data, *v.parsed, v.name, m_words));
        }
        Shown s;
        s.address = v.address;
        s.rect = v.rect;
        s.name = v.name;
        s.parsed = v.parsed;
        s.score = memo.score;
        scores.emplace(s.address, std::move(memo));
        shown.push_back(std::move(s));
    }
    m_scores = std::move(scores);
    m_shown = std::move(shown);
    m_scoredGeneration = m_settingsGeneration;

    ApplyCalibration();
}

// After a game patch the stat keys move: switch to the keys the waystones prove.
void WaystonePlugin::ApplyCalibration() {
    if (!m_calibration) return;
    const auto& tracked = m_data.GeneratedStats();
    std::string changed;   // English, for the log
    std::vector<KeyChange> changes;
    for (std::size_t i = 0; i < tracked.size(); ++i) {
        int* slot = m_settings.statAggregateKeys.Slot(tracked[i].statId);
        if (!slot) continue;
        const int replacement = m_calibration->Replacement(i, *slot);
        if (replacement == 0) continue;
        if (!changed.empty()) changed += ", ";
        changed += tracked[i].displayName + " " + std::to_string(*slot) + " -> " + std::to_string(replacement);
        changes.push_back(KeyChange{i, *slot, replacement});
        *slot = replacement;
    }
    if (changed.empty()) return;
    m_calibrationChanges = std::move(changes);
    ctx()->Log.Info(("Waystone Helper: Stat keys updated after a game change: " + changed + ".").c_str());
    SettingsChanged(true, /*byPlayer=*/false);
    Save();
}

const WaystonePlugin::Shown* WaystonePlugin::FindHovered(float mx, float my) const {
    for (const auto& s : m_shown)
        if (s.rect.Contains(mx, my)) return &s;
    return nullptr;
}

void WaystonePlugin::PollOverlayHotkey() {
    const int vk = m_settings.toggleOverlayVk;
    if (vk <= 0) {
        m_overlayHidden = false;
        m_toggleWasDown = false;
        return;
    }
    // Not while a key is being bound in the settings tab (the kit's capture
    // state) or while the player types into a Fixer text field. Marking the key
    // as held also makes a freshly bound key wait for its release before it
    // toggles anything.
    const bool field = ImGui::GetIO().WantTextInput || MenuWantsTextInput();
    // The game's own window, not Game.IsForeground(): that counts POEFixer's windows as the game.
    const HWND game = field ? ctx()->Game.GetGameWindow() : nullptr;
    const bool inGame = game && ::GetForegroundWindow() == game;
    if (PluginUi::IsCapturingHotkey() || WaystoneHelper::TypingBlocksHotkey(field, inGame)) {
        m_toggleWasDown = true;
        return;
    }
    const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    if (down && !m_toggleWasDown) m_overlayHidden = !m_overlayHidden;
    m_toggleWasDown = down;
}

bool WaystonePlugin::MenuWantsTextInput() const {
    // A separate menu window has its own ImGui context: a Fixer text field typed
    // into there does not show in the io of the overlay's context DrawUI runs in.
    ImGuiContext* const current = ImGui::GetCurrentContext();
    if (!m_menuContext || !current || m_menuContext == current) return false;
    ImGui::SetCurrentContext(m_menuContext);
    const bool typing = ImGui::GetIO().WantTextInput;
    ImGui::SetCurrentContext(current);
    return typing;
}

void WaystonePlugin::WriteDump() {
    std::string all = "[Waystone Helper " + std::string(PluginSDK_GetInfo()->version) + "] waystone dump\n";
    all += "visible waystones: " + std::to_string(m_shown.size()) + "\n";
    const auto& tracked = m_data.GeneratedStats();
    for (const auto& t : tracked)
        all += "stat key " + t.displayName + " = " + std::to_string(m_settings.statAggregateKeys.For(t.statId)) + "\n";
    all += "\n";
    int n = 0;
    for (const auto& s : m_shown) {
        if (n++ >= 12) break;
        all += "==================================================\n";
        all += WaystoneHelper::WaystoneScanner::BuildDebugDump(ctx(), s.address, s.name,
                                                               s.parsed ? s.parsed->sourcePath : std::string());
        all += "\n";
    }
    try {
        const auto dir = DirectoryPath() / "debug";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        m_dumpCount = std::min(n, 12);
        m_dumpStatus = FileIO::AtomicWrite(dir / "waystone-dump.txt", all) ? DumpStatus::Written : DumpStatus::Failed;
    } catch (...) {
        m_dumpStatus = DumpStatus::Failed;
    }
}

extern "C" PLUGIN_API PluginSDK::Plugin* CreatePlugin() { return new WaystonePlugin(); }
extern "C" PLUGIN_API void DestroyPlugin(PluginSDK::Plugin* p) { delete p; }
