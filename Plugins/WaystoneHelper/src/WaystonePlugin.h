#pragma once
// Waystone Helper: highlights waystones in every open item window (inventory,
// stash, guild stash) with an affix-count badge, map-stat badges, affix-group
// badges, a coloured border per border group and a hover breakdown.

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"

#include "config/Settings.h"
#include "game/StatKeyCalibrator.h"
#include "game/WaystoneData.h"
#include "game/WaystoneScanner.h"
#include "game/WaystoneScore.h"
#include "game/WaystoneWorker.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct ImGuiContext;

class WaystonePlugin : public PluginSDK::Plugin {
public:
    ~WaystonePlugin() override { m_worker.Stop(); }   // hot reload unloads the DLL: no thread may outlive it

    const char* GetName() const override { return "Waystone Helper"; }
    bool WantsOverlay() const override { return true; }

    void OnEnable(bool gameOpened) override;
    void OnDisable() override;
    void DrawUI() override;
    void DrawSettings() override;
    void SaveSettings() override;

private:
    using Clock = std::chrono::steady_clock;

    // A waystone on screen with what the settings make of it.
    struct Shown {
        std::uintptr_t address = 0;
        WaystoneHelper::ScreenRect rect;
        std::string name;
        std::shared_ptr<const WaystoneHelper::ParsedWaystone> parsed;
        std::shared_ptr<const WaystoneHelper::Score> score;
    };
    struct ScoreMemo {
        std::uint64_t parsedGeneration = 0;
        std::uint64_t settingsGeneration = 0;
        std::shared_ptr<const WaystoneHelper::Score> score;
    };

    // WaystonePlugin.cpp
    void BindImGui() const;
    void AdoptLoaded(WaystoneHelperConfig::LoadResult result);
    void RetryUnreadSettings();
    void AdoptFrame(const WaystoneHelper::ScanFrame& frame);
    void ApplyCalibration();
    const Shown* FindHovered(float mx, float my) const;
    void PollOverlayHotkey();
    bool MenuWantsTextInput() const;
    void PushOptions();
    void ResetScanState(bool resetCalibration);
    const WaystoneHelper::StatKeyCalibrator& Calibration() const {
        return m_calibration ? *m_calibration : m_noCalibration;
    }
    void SettingsChanged(bool rereadItems, bool byPlayer = true);
    void Rescore();
    void WriteDump();
    void Save();

    // ui/SettingsUi.cpp
    void DrawHeader();
    void DrawSectionOverlay();
    void DrawSectionMapStats();
    void DrawSectionAffixCount();
    void DrawSectionBorders();
    void DrawSectionAffixGroups();
    void DrawSectionDiagnostics();
    bool DrawBorderRule(int index, int count);
    bool DrawAffixGroup(int index, int count);
    void DrawAffixPicker(WaystoneHelperConfig::AffixGroup& g);
    bool DrawMinInput(const char* id, int* v, int maxV, const char* zeroText);

    WaystoneHelperConfig::Settings m_settings;
    bool m_loaded = false;
    bool m_dirty = false;
    // The file exists but could not be read or parsed: it is not written until the
    // player changes a setting (the host also saves every minute and on shutdown).
    bool m_writeBlocked = false;
    // A file that could not be read (locked) is read again a few times until then.
    int m_loadRetriesLeft = 0;
    Clock::time_point m_loadRetryAt{};
    std::uint64_t m_settingsGeneration = 1;
    std::string m_settingsNote;          // English, for the log
    WaystoneHelperConfig::LoadNote m_settingsNoteKind = WaystoneHelperConfig::LoadNote::None;   // worded in the tab
    // The score's breakdown is worded in the program language (PluginI18n): a
    // language switch re-scores like a settings change.
    WaystoneHelper::Words m_words;
    std::uint64_t m_textRevision = 0;

    WaystoneHelper::WaystoneData m_data;
    // Declared after m_data, which it reads: destroyed (and joined) before it.
    WaystoneHelper::WaystoneWorker m_worker{m_data};
    std::uint64_t m_scanEpoch = 0;       // frames scanned before the last reset are ignored
    std::uint64_t m_frameSeq = 0;        // last frame adopted
    std::shared_ptr<const WaystoneHelper::StatKeyCalibrator> m_calibration;   // from the last frame
    WaystoneHelper::StatKeyCalibrator m_noCalibration;
    WaystoneHelper::ScanStats m_lastStats;
    // The stat keys the last calibration switched, worded in the Diagnostics card.
    struct KeyChange {
        std::size_t stat = 0;   // index into m_data.GeneratedStats()
        int from = 0;
        int to = 0;
    };
    std::vector<KeyChange> m_calibrationChanges;

    std::vector<Shown> m_shown;
    std::unordered_map<std::uintptr_t, ScoreMemo> m_scores;
    std::uint64_t m_scoredGeneration = 0;
    Clock::time_point m_lastRescore{};
    std::uint64_t m_areaCounter = 0;
    double m_scanMsAvg = 0.0;

    // Overlay toggle hotkey (bound with PluginUi::HotkeyCapture).
    bool m_overlayHidden = false;
    bool m_toggleWasDown = false;
    // The ImGui context the settings tab was last drawn in: the host's menu, which
    // lives as long as the plugin. With a separate menu window it differs from the
    // overlay's context that DrawUI runs in.
    ImGuiContext* m_menuContext = nullptr;

    // Diagnostics.
    std::uintptr_t m_lastHoveredAddress = 0;
    std::string m_lastHoveredName;
    enum class DumpStatus { None, Written, Failed };
    DumpStatus m_dumpStatus = DumpStatus::None;
    int m_dumpCount = 0;

    // Affix group id -> the search text of its picker in the settings tab.
    std::unordered_map<std::string, std::string> m_affixSearch;
};
