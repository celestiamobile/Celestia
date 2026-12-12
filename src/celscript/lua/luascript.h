// luascript.h
//
// Copyright (C) 2019, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <celscript/common/script.h>
#include <iosfwd>
#include <vector>

class LuaState;
struct CelestiaConfig;
class CelestiaCore;
class ProgressNotifier;

namespace celestia::scripts
{

class LuaScript : public IScript
{
 public:
    LuaScript(CelestiaCore*);
    ~LuaScript() override;

    bool load(std::ifstream&, const std::filesystem::path&, std::string&);

    bool handleMouseButtonEvent(float x, float y, int button, bool down, bool cancelled) override;
    bool charEntered(const char*) override;
    bool handleKeyEvent(const char* key) override;
    bool handleTickEvent(double dt) override;
    bool tick(double) override;
    void processAsyncCallbacks(const std::function<bool()>& running) override;
    bool wantsKeyboard() const override;
    void markCanceled() override;

 private:
    CelestiaCore *m_appCore;
    std::unique_ptr<LuaState> m_celxScript;

    friend class LuaScriptPlugin;
};

class LuaScriptPlugin : public IScriptPlugin
{
 public:
    LuaScriptPlugin() = delete;
    LuaScriptPlugin(CelestiaCore *appCore) : IScriptPlugin(appCore) {};
    ~LuaScriptPlugin() override = default;
    LuaScriptPlugin(const LuaScriptPlugin&) = delete;
    LuaScriptPlugin(LuaScriptPlugin&&) = delete;
    LuaScriptPlugin& operator=(const LuaScriptPlugin&) = delete;
    LuaScriptPlugin& operator=(LuaScriptPlugin&&) = delete;

    bool isOurFile(const std::filesystem::path&) const override;
    std::unique_ptr<IScript> loadScript(const std::filesystem::path&) override;
};

class LuaHook : public IScriptHook
{
 public:
    LuaHook() = delete;
    LuaHook(CelestiaCore *appCore) : IScriptHook(appCore) {};
    ~LuaHook() override;
    LuaHook(const LuaHook&) = delete;
    LuaHook(LuaHook&&) = delete;
    LuaHook& operator=(const LuaHook&) = delete;
    LuaHook& operator=(LuaHook&&) = delete;

    bool call(const char *method) const override;
    bool call(const char *method, const char *keyName) const override;
    bool call(const char *method, float x, float y) const override;
    bool call(const char *method, float x, float y, int b, bool cancelled) const override;
    bool call(const char *method, double dt) const override;
    bool call(const char *method, int value) const override;
    bool call(const char *method, const char *name, float value) const override;
    bool wantsKeyboard() const override;
    void restrictCatalogContext() override;

 private:
    bool createPrivateContext(const std::string&);
    enum class Dispatch { Broadcast, Input, Resize };
    template<typename... Args>
    bool dispatch(const char* method, Dispatch mode, Args... args) const;

    std::vector<std::unique_ptr<LuaState>> m_states;
    // Catalog objects keep their original VM even if startup policy changes.
    std::vector<std::unique_ptr<LuaState>> m_privateContexts;

    friend bool CreateLuaEnvironment(CelestiaCore*, const CelestiaConfig*, ProgressNotifier*);
};

bool CreateLuaEnvironment(CelestiaCore *appCore, const CelestiaConfig *config, ProgressNotifier *progressNotifier = nullptr);

} // end namespace celestia::scripts
