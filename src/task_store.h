#pragma once

#include <windows.h>
#include <shlobj.h>
#include <filesystem>
#include <limits>
#include <memory>
#include <string>
#include <vector>
#include <sqlite3.h>

struct Task {
    long long id;
    std::wstring title;
    bool done;
};

class TaskStore {
public:
    TaskStore() = default;
    TaskStore(const TaskStore&) = delete;
    TaskStore& operator=(const TaskStore&) = delete;

    bool open(std::filesystem::path directory = {}) {
        if (db_) return true;
        if (directory.empty()) {
            PWSTR local = nullptr;
            if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &local))) {
                return fail(L"无法获取本地应用数据目录。");
            }
            directory = std::filesystem::path(local) / L"DesktopTodoExample" / L"DesktopTodo";
            CoTaskMemFree(local);
        } else if (!directory.is_absolute()) {
            return fail(L"测试数据目录必须是绝对路径。");
        }
        std::error_code ec;
        std::filesystem::create_directories(directory, ec);
        if (ec) return fail(L"无法创建数据目录 " + directory.wstring());

        const auto path = (directory / L"tasks.sqlite3").u8string();
        sqlite3* handle = nullptr;
        const int rc = sqlite3_open_v2(reinterpret_cast<const char*>(path.c_str()), &handle,
                                       SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
        db_.reset(handle);
        if (rc != SQLITE_OK || sqlite3_busy_timeout(db_.get(), 2500) != SQLITE_OK ||
            sqlite3_exec(
                db_.get(),
                "CREATE TABLE IF NOT EXISTS tasks (id INTEGER PRIMARY KEY AUTOINCREMENT, "
                "title TEXT NOT NULL, done INTEGER NOT NULL DEFAULT 0);"
                "CREATE TABLE IF NOT EXISTS view_preferences (key TEXT PRIMARY KEY, value INTEGER NOT NULL)",
                nullptr, nullptr, nullptr) != SQLITE_OK) {
            databaseError();
            db_.reset();
            return false;
        }
        error_.clear();
        return true;
    }

    bool list(std::vector<Task>& output) {
        Statement query(nullptr, &sqlite3_finalize);
        if (!prepare("SELECT id,title,done FROM tasks ORDER BY id", query)) return false;
        std::vector<Task> rows;
        int result;
        while ((result = sqlite3_step(query.get())) == SQLITE_ROW) {
            const auto* text = static_cast<const wchar_t*>(sqlite3_column_text16(query.get(), 1));
            if (!text) return databaseError();
            const int bytes = sqlite3_column_bytes16(query.get(), 1);
            rows.push_back({sqlite3_column_int64(query.get(), 0),
                            std::wstring(text, static_cast<size_t>(bytes) / sizeof(wchar_t)),
                            sqlite3_column_int(query.get(), 2) != 0});
        }
        if (result != SQLITE_DONE) return databaseError();
        output.swap(rows);
        return true;
    }

    bool readCompletedExpanded(bool& expanded) {
        Statement query(nullptr, &sqlite3_finalize);
        if (!prepare("SELECT value FROM view_preferences WHERE key='completed_expanded'", query)) return false;
        const int result = sqlite3_step(query.get());
        if (result != SQLITE_ROW && result != SQLITE_DONE) return databaseError();
        expanded = result == SQLITE_ROW && sqlite3_column_int(query.get(), 0) != 0;
        return true;
    }

    bool saveCompletedExpanded(bool expanded) {
        Statement query(nullptr, &sqlite3_finalize);
        if (!prepare("INSERT OR REPLACE INTO view_preferences(key,value) VALUES('completed_expanded',?)",
                     query))
            return false;
        if (sqlite3_bind_int(query.get(), 1, expanded) != SQLITE_OK) return databaseError();
        return write(query.get());
    }

    bool add(const std::wstring& title) {
        Statement query(nullptr, &sqlite3_finalize);
        if (title.empty()) return fail(L"请输入待办内容。");
        if (title.size() > static_cast<size_t>((std::numeric_limits<int>::max)()) / sizeof(wchar_t)) {
            return fail(L"待办内容过长。");
        }
        if (!prepare("INSERT INTO tasks(title) VALUES(?)", query)) return false;
        if (sqlite3_bind_text16(query.get(), 1, title.c_str(),
                                static_cast<int>(title.size() * sizeof(wchar_t)), SQLITE_STATIC) != SQLITE_OK) {
            return databaseError();
        }
        return write(query.get());
    }

    bool setDone(long long id, bool done) {
        Statement query(nullptr, &sqlite3_finalize);
        if (!prepare("UPDATE tasks SET done=? WHERE id=?", query)) return false;
        if (sqlite3_bind_int(query.get(), 1, done) != SQLITE_OK ||
            sqlite3_bind_int64(query.get(), 2, id) != SQLITE_OK) return databaseError();
        return write(query.get());
    }

    bool restore(const Task& task) {
        Statement query(nullptr, &sqlite3_finalize);
        if (!prepare("INSERT INTO tasks(id,title,done) VALUES (?,?,?)", query)) return false;
        if (sqlite3_bind_int64(query.get(), 1, task.id) != SQLITE_OK ||
            sqlite3_bind_text16(query.get(), 2, task.title.c_str(), -1, SQLITE_STATIC) != SQLITE_OK ||
            sqlite3_bind_int(query.get(), 3, task.done) != SQLITE_OK) return databaseError();
        return write(query.get());
    }

    bool remove(long long id) {
        Statement query(nullptr, &sqlite3_finalize);
        if (!prepare("DELETE FROM tasks WHERE id=?", query)) return false;
        if (sqlite3_bind_int64(query.get(), 1, id) != SQLITE_OK) return databaseError();
        return write(query.get());
    }

    const std::wstring& error() const { return error_; }

private:
    static_assert(sizeof(wchar_t) == 2, "Windows UTF-16 strings required.");
    using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, &sqlite3_close};
    std::wstring error_;

    bool fail(std::wstring message) {
        error_ = std::move(message);
        return false;
    }

    bool databaseError() {
        auto message = db_ ? static_cast<const wchar_t*>(sqlite3_errmsg16(db_.get())) : nullptr;
        return fail(message ? message : L"无法打开待办数据库。");
    }

    bool prepare(const char* sql, Statement& query) {
        error_.clear();
        if (!db_) return fail(L"待办数据库尚未打开。");
        sqlite3_stmt* handle = nullptr;
        const int rc = sqlite3_prepare_v2(db_.get(), sql, -1, &handle, nullptr);
        query.reset(handle);
        return rc == SQLITE_OK || databaseError();
    }

    bool write(sqlite3_stmt* query) {
        if (sqlite3_step(query) != SQLITE_DONE) return databaseError();
        if (!sqlite3_changes(db_.get())) return fail(L"这项待办已被删除，请刷新列表。");
        return true;
    }
};
