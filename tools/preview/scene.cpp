#include "scene.h"
#include <windows.h>
#include <wincodec.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cubays/cubays.h>
#include "json.h"
#include "log.h"

namespace preview {

namespace {

std::string lowerAscii(std::string s)
{
    for (auto& c : s) if ((unsigned char)c < 0x80) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::wstring resolvePath(const std::wstring& baseDir, const std::string& raw)
{
    if (raw.empty()) return {};
    std::wstring w = cucu::widen(raw);
    std::replace(w.begin(), w.end(), L'/', L'\\');
    std::filesystem::path p(w);
    if (p.is_absolute()) return p.lexically_normal().wstring();
    return (std::filesystem::path(baseDir) / p).lexically_normal().wstring();
}

int parseButton(const std::string& s, int def)
{
    std::string l = lowerAscii(s);
    if (l == "left") return CU_BUTTON_LEFT;
    if (l == "right") return CU_BUTTON_RIGHT;
    if (l == "middle") return CU_BUTTON_MIDDLE;
    return def;
}

int parseModifiers(const cucu::json::Value& arr)
{
    if (arr.kind != cucu::json::Value::Arr) return 0;
    int m = 0;
    for (const auto& item : arr.a) {
        std::string l = lowerAscii(item.str());
        if (l == "shift") m |= CU_MOD_SHIFT;
        else if (l == "ctrl" || l == "control") m |= CU_MOD_CTRL;
        else if (l == "alt") m |= CU_MOD_ALT;
    }
    return m;
}

bool parsePoint(const cucu::json::Value& v, float& x, float& y)
{
    if (v.kind != cucu::json::Value::Arr || v.a.size() < 2) return false;
    x = (float)v.a[0].num(0.0);
    y = (float)v.a[1].num(0.0);
    return true;
}

} // namespace

bool loadScene(const std::wstring& path, Scene& out, std::string& err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        err = "cannot open scene file";
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();

    cucu::json::Value root;
    if (!cucu::json::parse(ss.str(), root, err)) return false;
    if (root.kind != cucu::json::Value::Obj) {
        err = "scene root must be a JSON object";
        return false;
    }

    Scene s;
    std::filesystem::path sp = std::filesystem::absolute(std::filesystem::path(path)).lexically_normal();
    s.scenePath = sp.wstring();
    s.sceneDir = sp.parent_path().wstring();

    s.cubaseDir = resolvePath(s.sceneDir, root["cubaseDir"].str());
    s.modDir = resolvePath(s.sceneDir, root["mod"].str());
    if (s.modDir.empty()) {
        err = "missing required \"mod\" folder in scene JSON";
        return false;
    }
    if (!root["projectDir"].str().empty())
        s.projectDir = cucu::narrow(resolvePath(s.sceneDir, root["projectDir"].str()));

    const auto& cv = root["canvas"];
    std::string zoneStr = lowerAscii(root["zone"].str());
    if (zoneStr.empty() && cv.kind == cucu::json::Value::Obj)
        zoneStr = lowerAscii(cv["zone"].str());
    if (zoneStr == "right" || zoneStr == "rightzone" || zoneStr == "right_zone")
        s.zone = CU_ZONE_RIGHT;
    else
        s.zone = CU_ZONE_LOWER;

    const double defW = (s.zone == CU_ZONE_RIGHT) ? 225.0 : 1000.0;
    const double defH = (s.zone == CU_ZONE_RIGHT) ? 800.0 : 350.0;
    s.width = (float)defW;
    s.height = (float)defH;
    if (cv.kind == cucu::json::Value::Obj) {
        s.width = (float)std::max(1.0, cv["w"].num(defW));
        s.height = (float)std::max(1.0, cv["h"].num(defH));
        s.scale = (float)std::max(0.25, cv["scale"].num(1.0));
    }

    std::string lang = lowerAscii(root["language"].str("en"));
    s.language = (lang == "zh") ? "zh" : "en";

    const auto& cols = root["colors"];
    if (cols.kind == cucu::json::Value::Obj) {
        for (const auto& [k, v] : cols.o) {
            if (v.kind == cucu::json::Value::Str) s.colors[k] = v.s;
        }
    }

    const auto& set = root["settings"];
    if (set.kind == cucu::json::Value::Obj) {
        for (const auto& [k, v] : set.o) {
            if (v.kind == cucu::json::Value::Str) s.settings[k] = v.s;
            else if (v.kind == cucu::json::Value::Bool) s.settings[k] = v.b ? "true" : "false";
            else if (v.kind == cucu::json::Value::Num) {
                char buf[64];
                snprintf(buf, sizeof buf, "%.17g", v.n);
                s.settings[k] = buf;
            }
        }
    }

    const auto& tr = root["track"];
    if (tr.kind == cucu::json::Value::Obj) {
        s.track.present = true;
        s.track.name = tr["name"].str();
        s.track.slots = std::max(0, (int)tr["slots"].num(16.0));
        const auto& insArr = tr["inserts"];
        if (insArr.kind == cucu::json::Value::Arr) {
            for (const auto& iv : insArr.a) {
                if (iv.kind != cucu::json::Value::Obj) continue;
                InsertState ins;
                ins.slot = (int)iv["slot"].num(0.0);
                if (ins.slot >= s.track.slots) s.track.slots = ins.slot + 1;
                ins.name = iv["name"].str();
                ins.active = iv["active"].boolean(true);
                ins.bypassed = iv["bypassed"].boolean(false);
                ins.editorShown = iv["editorShown"].boolean(false);
                const auto& em = iv["embed"];
                if (em.kind == cucu::json::Value::Obj) {
                    ins.embed.enabled = em["enabled"].boolean(true);
                    ins.embed.width = (float)std::max(40.0, em["w"].num(620.0));
                    ins.embed.height = (float)std::max(40.0, em["h"].num(260.0));
                    ins.embed.canResize = em["canResize"].boolean(false);
                }
                const auto& tb = iv["topbar"];
                if (tb.kind == cucu::json::Value::Obj) {
                    auto& m = ins.topbar;
                    m.hasAutomation = tb["hasAutomation"].boolean(m.hasAutomation);
                    m.hasAB = tb["hasAB"].boolean(m.hasAB);
                    m.hasSidechain = tb["hasSidechain"].boolean(m.hasSidechain);
                    m.hasMidiInput = tb["hasMidiInput"].boolean(m.hasMidiInput);
                    m.multiProgram = tb["multiProgram"].boolean(m.multiProgram);
                    m.supportsModulation = tb["supportsModulation"].boolean(m.supportsModulation);
                    m.hasQuickControls = tb["hasQuickControls"].boolean(m.hasQuickControls);
                    m.readEnabled = tb["readEnabled"].boolean(m.readEnabled);
                    m.writeEnabled = tb["writeEnabled"].boolean(m.writeEnabled);
                    m.writeActive = tb["writeActive"].boolean(m.writeActive);
                    m.abIsB = tb["abIsB"].boolean(m.abIsB);
                    m.sidechainActive = tb["sidechainActive"].boolean(m.sidechainActive);
                    m.midiSignal = tb["midiSignal"].boolean(m.midiSignal);
                    m.hasModulationConnections = tb["hasModulationConnections"].boolean(m.hasModulationConnections);
                    m.modulationsOpen = tb["modulationsOpen"].boolean(m.modulationsOpen);
                    m.quickControlsOpen = tb["quickControlsOpen"].boolean(m.quickControlsOpen);
                    m.qcFocusActive = tb["qcFocusActive"].kind == cucu::json::Value::Bool
                        ? (tb["qcFocusActive"].b ? 1 : 0) : (int)tb["qcFocusActive"].num(m.qcFocusActive);
                    m.qcFocusLock = (int)tb["qcFocusLock"].num(m.qcFocusLock);
                    m.preset = tb["preset"].str();
                    m.qcLockedName = tb["qcLockedName"].str();
                    const auto& prArr = tb["presets"];
                    if (prArr.kind == cucu::json::Value::Arr) {
                        for (const auto& pv : prArr.a)
                            if (pv.kind == cucu::json::Value::Str) m.presets.push_back(pv.s);
                    }
                    if (!m.presets.empty()) {
                        if (m.preset.empty()) {
                            m.preset = m.presets[0];
                            m.presetIndex = 0;
                        } else {
                            for (size_t pi = 0; pi < m.presets.size(); ++pi)
                                if (m.presets[pi] == m.preset) { m.presetIndex = (int)pi; break; }
                        }
                    }
                }
                const auto& pArr = iv["params"];
                if (pArr.kind == cucu::json::Value::Arr) {
                    uint32_t nextId = 1;
                    for (const auto& pv : pArr.a) {
                        if (pv.kind != cucu::json::Value::Obj) continue;
                        ParamState p;
                        p.id = pv["id"].kind == cucu::json::Value::Num ? (uint32_t)pv["id"].n : nextId;
                        nextId = p.id + 1;
                        p.title = pv["title"].str();
                        p.shortTitle = pv["shortTitle"].str();
                        p.units = pv["units"].str();
                        p.stepCount = (int32_t)pv["stepCount"].num(0.0);
                        p.defaultNormalized = pv["default"].num(0.5);
                        p.flags = (int32_t)pv["flags"].num(0.0);
                        p.value = pv["value"].kind == cucu::json::Value::Num ? pv["value"].n : p.defaultNormalized;
                        if (pv["display"].kind == cucu::json::Value::Str) {
                            p.display = pv["display"].s;
                            p.hasDisplay = true;
                        }
                        ins.params.push_back(std::move(p));
                    }
                }
                s.track.inserts.push_back(std::move(ins));
            }
        }
    }

    const auto& scr = root["script"];
    if (scr.kind == cucu::json::Value::Arr) {
        for (size_t idx = 0; idx < scr.a.size(); ++idx) {
            const auto& st = scr.a[idx];
            if (st.kind != cucu::json::Value::Obj) {
                err = "script step " + std::to_string(idx) + " must be an object";
                return false;
            }
            ScriptStep step;
            step.modifiers = parseModifiers(st["mods"]);
            if (!st["shot"].isNull()) {
                step.kind = ScriptStep::Shot;
                step.name = st["shot"].str("shot");
            } else if (!st["move"].isNull()) {
                step.kind = ScriptStep::Move;
                if (!parsePoint(st["move"], step.x, step.y)) {
                    err = "script step " + std::to_string(idx) + ": invalid \"move\" coords";
                    return false;
                }
                if (!st["button"].isNull()) {
                    step.hasButtons = true;
                    step.buttons = parseButton(st["button"].str(), 0);
                }
            } else if (!st["down"].isNull()) {
                step.kind = ScriptStep::Down;
                if (!parsePoint(st["down"], step.x, step.y)) {
                    err = "script step " + std::to_string(idx) + ": invalid \"down\" coords";
                    return false;
                }
                step.button = parseButton(st["button"].str("left"), CU_BUTTON_LEFT);
            } else if (!st["up"].isNull()) {
                step.kind = ScriptStep::Up;
                if (!parsePoint(st["up"], step.x, step.y)) {
                    err = "script step " + std::to_string(idx) + ": invalid \"up\" coords";
                    return false;
                }
                step.button = parseButton(st["button"].str("left"), CU_BUTTON_LEFT);
            } else if (!st["double"].isNull()) {
                step.kind = ScriptStep::Double;
                if (!parsePoint(st["double"], step.x, step.y)) {
                    err = "script step " + std::to_string(idx) + ": invalid \"double\" coords";
                    return false;
                }
                step.button = parseButton(st["button"].str("left"), CU_BUTTON_LEFT);
            } else if (!st["wheel"].isNull()) {
                step.kind = ScriptStep::Wheel;
                if (!parsePoint(st["wheel"], step.x, step.y)) {
                    err = "script step " + std::to_string(idx) + ": invalid \"wheel\" coords";
                    return false;
                }
                step.dy = (float)st["dy"].num(0.0);
                step.dx = (float)st["dx"].num(0.0);
            } else if (!st["leave"].isNull()) {
                step.kind = ScriptStep::Leave;
            } else if (!st["key"].isNull()) {
                step.kind = ScriptStep::Key;
                step.key = st["key"].str();
                if (st["down"].kind == cucu::json::Value::Bool) {
                    step.hasDown = true;
                    step.keyDown = st["down"].b;
                }
            } else if (!st["wait"].isNull()) {
                step.kind = ScriptStep::Wait;
                step.waitMs = std::max(0, (int)st["wait"].num(0.0));
            } else {
                err = "script step " + std::to_string(idx) + ": unrecognized action";
                return false;
            }
            s.script.push_back(std::move(step));
        }
    }

    out = std::move(s);
    return true;
}

bool writeTempStyleJson(const std::wstring& dataDir, const Scene& scene)
{
    std::wstring path = dataDir + L"\\style.json";
    if (scene.colors.empty()) {
        DeleteFileW(path.c_str());
        return true;
    }
    std::ostringstream oss;
    oss << "{\n  \"colors\": {\n";
    size_t i = 0;
    for (const auto& [k, v] : scene.colors) {
        oss << "    \"" << jsonEscape(k) << "\": \"" << jsonEscape(v) << "\"";
        oss << (++i < scene.colors.size() ? ",\n" : "\n");
    }
    oss << "  }\n}\n";
    return writeTextFile(path, oss.str());
}

bool savePng(const std::wstring& path, std::vector<uint32_t>& px, unsigned int w, unsigned int h)
{
    if (w == 0 || h == 0 || px.size() < (size_t)w * h) return false;
    for (auto& p : px) p |= 0xFF000000u;

    IWICImagingFactory* f = nullptr;
    IWICStream* s = nullptr;
    IWICBitmapEncoder* e = nullptr;
    IWICBitmapFrameEncode* fr = nullptr;
    bool ok = false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
        SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &e)) &&
        SUCCEEDED(e->Initialize(s, WICBitmapEncoderNoCache)) && SUCCEEDED(e->CreateNewFrame(&fr, nullptr)) &&
        SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(w, h)) &&
        SUCCEEDED(fr->SetPixelFormat(&fmt)) && IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA) &&
        SUCCEEDED(fr->WritePixels(h, w * 4, w * h * 4, reinterpret_cast<BYTE*>(px.data()))) &&
        SUCCEEDED(fr->Commit()) && SUCCEEDED(e->Commit())) {
        ok = true;
    }
    if (fr) fr->Release();
    if (e) e->Release();
    if (s) s->Release();
    if (f) f->Release();
    return ok;
}

bool writeTextFile(const std::wstring& path, const std::string& text)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    BOOL ok = WriteFile(f, text.data(), (DWORD)text.size(), &n, nullptr);
    CloseHandle(f);
    return ok && n == text.size();
}

std::string jsonEscape(const std::string& s)
{
    std::string o;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += (char)c; }
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += (char)c;
    }
    return o;
}

std::string fileSafeName(const std::string& s)
{
    std::string o;
    for (unsigned char c : s)
        o += (std::isalnum(c) || c == '-' || c == '_' || c == '.') ? (char)c : '_';
    return o.empty() ? "shot" : o;
}

} // namespace preview
