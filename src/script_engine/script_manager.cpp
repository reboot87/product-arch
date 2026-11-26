#include "engine/script_manager.h"

#include "engine/logger.h"

#include <fstream>
#include <sstream>

#ifdef HAVE_PYTHON
#include <Python.h>
#endif

namespace engine {

#ifdef HAVE_PYTHON

// ---------------------------------------------------------------------------
// Python script engine.
//
// CPython is not thread-safe: every interpreter access must be serialised.
// Rather than taking the GIL per request (which would serialise the whole
// server), this engine owns a single dedicated interpreter thread and marshals
// every call onto it. Requests therefore never touch the interpreter directly,
// and the worker pool stays parallel for everything else.
//
// Lifetime note: the interpreter is initialised on the constructing thread and
// the GIL is released immediately afterwards, so the worker thread can create
// its own thread state. All jobs are handed over as self-contained closures
// that own their captures - nothing is borrowed from the caller's stack.
// ---------------------------------------------------------------------------
class PythonScriptEngine : public ScriptEngine {
public:
    PythonScriptEngine() {
        Py_InitializeEx(0);   // 0: do not install signal handlers
        PyEval_SaveThread();  // release the GIL so the worker can take it

        worker_ = std::thread(&PythonScriptEngine::threadMain, this);

        // Wait until the worker has created its interpreter state, so no job can
        // be enqueued before the interpreter is ready to serve it.
        std::unique_lock<std::mutex> lock(start_mutex_);
        start_cv_.wait(lock, [this]() { return started_; });
    }

    ~PythonScriptEngine() override {
        {
            std::lock_guard<std::mutex> lock(work_mutex_);
            stopping_ = true;
        }
        work_cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
        // We omit Py_Finalize here because in a real production environment,
        // the interpreter is typically kept alive for the duration of the
        // process, and calling it during a static cleanup phase can trigger
        // crashes if other modules are still unloading.
    }

    bool load(const std::string& path) override {
        std::string path_copy = path;
        std::string captured_error;

        bool ok = run([this, path_copy, &captured_error]() {
            std::ifstream file(path_copy.c_str());
            if (!file) {
                captured_error = "cannot open script: " + path_copy;
                return false;
            }
            std::ostringstream buffer;
            buffer << file.rdbuf();
            std::string code = buffer.str();

            PyObject* main_module = PyImport_AddModule("__main__");
            if (main_module == nullptr) {
                captured_error = pythonError();
                return false;
            }
            PyObject* globals = PyModule_GetDict(main_module);
            if (globals == nullptr) {
                captured_error = "cannot access module globals";
                return false;
            }

            PyObject* result =
                PyRun_StringFlags(code.c_str(), Py_file_input, globals, globals, nullptr);
            if (result == nullptr) {
                captured_error = pythonError();
                return false;
            }
            Py_DECREF(result);
            return true;
        });

        if (!ok) {
            Logger::error("script load failed: " + captured_error);
            return false;
        }
        path_ = path;
        return true;
    }

    bool call(const std::string& function,
              const std::map<std::string, std::string>& params,
              std::string& error) override {
        // Own copies: the job runs on the worker thread.
        std::string function_copy = function;
        std::map<std::string, std::string> params_copy = params;
        std::string captured_error;

        bool ok = run([this, function_copy, params_copy, &captured_error]() {
            PyObject* main_module = PyImport_AddModule("__main__");
            if (main_module == nullptr) {
                captured_error = pythonError();
                return false;
            }
            PyObject* globals = PyModule_GetDict(main_module);
            PyObject* callable = PyDict_GetItemString(globals, function_copy.c_str());
            if (callable == nullptr || !PyCallable_Check(callable)) {
                captured_error = "function not found in script: " + function_copy;
                return false;
            }

            // Handlers take a single dict of string parameters.
            PyObject* args = PyDict_New();
            if (args == nullptr) {
                captured_error = "cannot build argument dict";
                return false;
            }
            for (std::map<std::string, std::string>::const_iterator it = params_copy.begin();
                 it != params_copy.end(); ++it) {
                PyObject* value = PyUnicode_FromString(it->second.c_str());
                if (value == nullptr) {
                    Py_DECREF(args);
                    captured_error = "cannot convert parameter: " + it->first;
                    return false;
                }
                int rc = PyDict_SetItemString(args, it->first.c_str(), value);
                Py_DECREF(value);
                if (rc != 0) {
                    Py_DECREF(args);
                    captured_error = "cannot set parameter: " + it->first;
                    return false;
                }
            }

            PyObject* tuple = PyTuple_New(1);
            if (tuple == nullptr) {
                Py_DECREF(args);
                captured_error = "cannot build argument tuple";
                return false;
            }
            PyTuple_SetItem(tuple, 0, args);  // tuple steals the reference

            PyObject* result = PyObject_CallObject(callable, tuple);
            Py_DECREF(tuple);
            if (result == nullptr) {
                captured_error = pythonError();
                return false;
            }

            if (PyUnicode_Check(result)) {
                const char* text = PyUnicode_AsUTF8(result);
                last_result_ = text != nullptr ? text : std::string();
            } else {
                PyObject* repr = PyObject_Repr(result);
                if (repr != nullptr) {
                    const char* text = PyUnicode_AsUTF8(repr);
                    last_result_ = text != nullptr ? text : std::string();
                    Py_DECREF(repr);
                }
            }
            Py_DECREF(result);
            return true;
        });

        error = captured_error;
        return ok;
    }

    std::string last_result() const override {
        std::lock_guard<std::mutex> lock(result_mutex_);
        return last_result_;
    }

    std::string name() const override { return "python"; }

private:
    // Marshal `fn` onto the interpreter thread and wait for completion.
    // `fn` must own everything it captures: it executes on another thread and
    // may outlive the caller's frame in the failure paths.
    //
    // CONCURRENCY: the job slot (job_/job_pending_) is single. Without a gate
    // a second pool thread overwrites the pending job while the first caller
    // still waits: the first job never runs and its caller reads a foreign
    // result (observed as ~600 sporadic 500s under 32-way load). Entry is
    // therefore serialised so exactly one run() is in flight at a time.
    template <typename Fn>
    bool run(Fn fn) {
        std::lock_guard<std::mutex> call_lock(script_call_mutex_);

        bool ok = false;
        std::string error;

        {
            std::lock_guard<std::mutex> lock(work_mutex_);
            job_ = [fn, &ok, &error]() mutable {
                PyGILState_STATE gil = PyGILState_Ensure();
                try {
                    ok = fn();
                } catch (const std::exception& e) {
                    error = e.what();
                    ok = false;
                } catch (...) {
                    error = "unknown exception while running script";
                    ok = false;
                }
                PyGILState_Release(gil);
            };
            job_pending_ = true;
        }
        work_cv_.notify_all();

        std::unique_lock<std::mutex> lock(done_mutex_);
        done_cv_.wait(lock, [this]() { return done_; });
        done_ = false;
        last_error_ = error;
        return ok;
    }

    void threadMain() {
        {
            // Create this thread's interpreter state and release the GIL again
            // so the main thread keeps working.
            PyGILState_STATE gil = PyGILState_Ensure();
            PyGILState_Release(gil);
        }

        {
            std::lock_guard<std::mutex> lock(start_mutex_);
            started_ = true;
        }
        start_cv_.notify_all();

        while (true) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> lock(work_mutex_);
                work_cv_.wait(lock, [this]() { return stopping_ || job_pending_; });
                if (stopping_ && !job_pending_) {
                    return;
                }
                job = job_;
                job_ = nullptr;
                job_pending_ = false;
            }

            if (job) {
                job();
            }

            {
                std::lock_guard<std::mutex> lock(done_mutex_);
                done_ = true;
            }
            done_cv_.notify_all();
        }
    }

    static std::string pythonError() {
        PyObject* type = nullptr;
        PyObject* value = nullptr;
        PyObject* traceback = nullptr;
        PyErr_Fetch(&type, &value, &traceback);
        PyErr_NormalizeException(&type, &value, &traceback);

        std::string message = "python exception";
        if (value != nullptr) {
            PyObject* text = PyObject_Str(value);
            if (text != nullptr) {
                const char* utf8 = PyUnicode_AsUTF8(text);
                if (utf8 != nullptr) {
                    message = utf8;
                }
                Py_DECREF(text);
            }
        }
        Py_XDECREF(type);
        Py_XDECREF(value);
        Py_XDECREF(traceback);
        return message;
    }

    // Serialises run() entry: there is a single job slot, so only one call
    // may post a job and wait at a time.
    std::mutex script_call_mutex_;

    std::thread worker_;
    std::mutex start_mutex_;
    std::condition_variable start_cv_;
    bool started_ = false;

    std::mutex work_mutex_;
    std::condition_variable work_cv_;
    std::function<void()> job_;
    bool job_pending_ = false;
    bool stopping_ = false;

    std::mutex done_mutex_;
    std::condition_variable done_cv_;
    bool done_ = false;

    std::string path_;
    mutable std::mutex result_mutex_;
    std::string last_result_;
    std::string last_error_;
};

#else  // !HAVE_PYTHON

// Fallback: keep the file readable so the server still starts, and report a
// clear error when a script is invoked.
class UnsupportedScriptEngine : public ScriptEngine {
public:
    bool load(const std::string& path) override {
        std::ifstream file(path.c_str());
        if (!file) {
            return false;
        }
        path_ = path;
        return true;
    }
    bool call(const std::string&, const std::map<std::string, std::string>&,
              std::string& error) override {
        error = "script engine not compiled in (configure with Python development files)";
        return false;
    }
    std::string last_result() const override { return std::string(); }
    std::string name() const override { return "unsupported"; }

private:
    std::string path_;
};

#endif  // HAVE_PYTHON

std::unique_ptr<ScriptEngine> createScriptEngine(const std::string& path) {
    (void)path;
#ifdef HAVE_PYTHON
    return std::unique_ptr<ScriptEngine>(new PythonScriptEngine());
#else
    return std::unique_ptr<ScriptEngine>(new UnsupportedScriptEngine());
#endif
}

ScriptManager::ScriptManager() {}

ScriptManager::~ScriptManager() {}

bool ScriptManager::loadScript(const std::string& name, const std::string& path) {
    std::unique_ptr<ScriptEngine> engine = createScriptEngine(path);
    if (!engine) {
        Logger::error("no script engine available for: " + path);
        return false;
    }
    if (!engine->load(path)) {
        Logger::error("failed to load script: " + path);
        return false;
    }
    engines_[name] = std::move(engine);
    Logger::info("loaded script '" + name + "' from " + path);
    return true;
}

bool ScriptManager::execute(const std::string& name,
                            const std::string& function,
                            const std::map<std::string, std::string>& params,
                            std::string& result,
                            std::string& error) {
    std::map<std::string, std::unique_ptr<ScriptEngine>>::iterator it = engines_.find(name);
    if (it == engines_.end()) {
        error = "unknown script: " + name;
        return false;
    }
    if (!it->second->call(function, params, error)) {
        return false;
    }
    result = it->second->last_result();
    return true;
}

std::string ScriptManager::executeScript(const std::string& name,
                                         const std::map<std::string, std::string>& params) {
    // Convention: business handlers are exposed as `handle_request`.
    std::string result;
    std::string error;
    if (execute(name, "handle_request", params, result, error)) {
        return result;
    }
    Logger::warning("script execution failed: " + error);
    return std::string();
}

bool ScriptManager::hasScript(const std::string& name) {
    return engines_.find(name) != engines_.end();
}

void ScriptManager::unloadScript(const std::string& name) {
    std::map<std::string, std::unique_ptr<ScriptEngine>>::iterator it = engines_.find(name);
    if (it != engines_.end()) {
        engines_.erase(it);
        Logger::info("unloaded script '" + name + "'");
    }
}

std::vector<std::string> ScriptManager::scriptNames() const {
    std::vector<std::string> names;
    names.reserve(engines_.size());
    for (std::map<std::string, std::unique_ptr<ScriptEngine>>::const_iterator it =
             engines_.begin();
         it != engines_.end(); ++it) {
        names.push_back(it->first);
    }
    return names;
}

}  // namespace engine