#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace preview {

struct ParamState {
    uint32_t id = 0;
    std::string title;
    std::string shortTitle;
    std::string units;
    int32_t stepCount = 0;
    double defaultNormalized = 0.5;
    int32_t flags = 0;
    double value = 0.5;
    std::string display;
    bool hasDisplay = false;
    bool edited = false;
};

struct TopbarMock {
    bool hasAutomation = true;
    bool hasAB = true;
    bool hasSidechain = false;
    bool hasMidiInput = false;
    bool multiProgram = false;
    bool supportsModulation = true;
    bool hasQuickControls = true;

    bool readEnabled = false;
    bool writeEnabled = false;
    bool writeActive = false;
    bool abIsB = false;
    bool sidechainActive = false;
    bool midiSignal = false;
    bool hasModulationConnections = false;
    bool modulationsOpen = false;
    bool quickControlsOpen = false;
    int  qcFocusActive = 0;
    int  qcFocusLock = 0;
    std::string preset;
    std::vector<std::string> presets;
    int presetIndex = 0;
    std::string qcLockedName;
};

struct EmbedMock {
    bool  enabled = false;
    float width = 620.f;
    float height = 260.f;
    bool  canResize = false;
};

struct InsertState {
    int slot = 0;
    std::string name;
    bool active = true;
    bool bypassed = false;
    bool editorShown = false;
    EmbedMock embed;
    TopbarMock topbar;
    std::vector<ParamState> params;
};

struct TrackState {
    bool present = false;
    std::string name;
    int slots = 16;
    std::vector<InsertState> inserts;
};

struct ScriptStep {
    enum Kind { Shot, Move, Down, Up, Double, Wheel, Leave, Key, Wait };
    Kind kind = Shot;
    std::string name;
    float x = 0.f;
    float y = 0.f;
    int button = 0;
    bool hasButtons = false;
    int buttons = 0;
    int modifiers = 0;
    float dx = 0.f;
    float dy = 0.f;
    std::string key;
    bool hasDown = false;
    bool keyDown = true;
    int waitMs = 0;
};

struct Scene {
    std::wstring scenePath;
    std::wstring sceneDir;
    std::wstring cubaseDir;
    std::wstring modDir;
    std::string projectDir;
    uint32_t zone = 1u << 0;           // CU_ZONE_LOWER default; CU_ZONE_RIGHT for Right Zone scenes
    float width = 1000.f;
    float height = 350.f;
    float scale = 1.f;
    std::string language = "en";
    std::map<std::string, std::string> colors;
    std::map<std::string, std::string> settings;
    TrackState track;
    std::vector<ScriptStep> script;
};

bool loadScene(const std::wstring& path, Scene& out, std::string& err);
bool writeTempStyleJson(const std::wstring& dataDir, const Scene& scene);
bool savePng(const std::wstring& path, std::vector<uint32_t>& px, unsigned int w, unsigned int h);
bool writeTextFile(const std::wstring& path, const std::string& text);
std::string jsonEscape(const std::string& s);
std::string fileSafeName(const std::string& s);

} // namespace preview
