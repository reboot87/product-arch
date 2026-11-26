#pragma once

// Hot-loadable script engines.
//
// The C++ core stays fixed; business rules live in external scripts. The
// interface is deliberately small so additional languages (Lua, JavaScript)
// can be added without touching the core:
//
//   bool load(path)          - load/compile a script
//   bool call(fn, params, out_error) - invoke a function with string params
//   std::string last_result() - value returned by the last call
//
// Implementations must be internally synchronised: the server dispatches
// requests from a bounded worker pool, so calls happen concurrently.

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace engine {

class ScriptEngine {
public:
    virtual ~ScriptEngine() {}
    virtual bool load(const std::string& path) = 0;
    virtual bool call(const std::string& function,
                      const std::map<std::string, std::string>& params,
                      std::string& error) = 0;
    virtual std::string last_result() const = 0;
    virtual std::string name() const = 0;

    // Legacy helpers kept for source compatibility with earlier call sites.
    bool loadScript(const std::string& path) { return load(path); }
    std::string getResult() const { return last_result(); }
};

class ScriptManager {
public:
    ScriptManager();
    ~ScriptManager();

    ScriptManager(const ScriptManager&) = delete;
    ScriptManager& operator=(const ScriptManager&) = delete;

    // Register a script under `name`.
    bool loadScript(const std::string& name, const std::string& path);

    // Invoke `function` inside `name`. Returns true on success; `error` is
    // filled on failure.
    bool execute(const std::string& name,
                 const std::string& function,
                 const std::map<std::string, std::string>& params,
                 std::string& result,
                 std::string& error);

    // Convenience wrapper returning the result (empty string on failure).
    std::string executeScript(const std::string& name,
                              const std::map<std::string, std::string>& params);

    bool hasScript(const std::string& name);
    void unloadScript(const std::string& name);
    std::vector<std::string> scriptNames() const;

private:
    std::map<std::string, std::unique_ptr<ScriptEngine>> engines_;
};

// Factory: the server picks the engine matching the file extension.
std::unique_ptr<ScriptEngine> createScriptEngine(const std::string& path);

}  // namespace engine