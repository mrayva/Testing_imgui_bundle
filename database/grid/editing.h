#pragma once

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_stdlib.h"

namespace db {

// a change the grid asks the owner of the data to make
struct CellEdit {
    std::uint64_t rowId = 0;
    int column = -1;
    std::string value;
    bool null = false;
};

// delimited text as spreadsheets and the grid's own copy write it
inline std::vector<std::vector<std::string>> ParseDelimited(std::string_view text, char delimiter) {
    if (!text.empty() && text.back() == '\n') text.remove_suffix(1);
    if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
    std::vector<std::vector<std::string>> rows(1, std::vector<std::string>(1));
    bool quoted = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        std::string& cell = rows.back().back();
        if (quoted) {
            if (c != '"') cell += c;
            else if (i + 1 < text.size() && text[i + 1] == '"') cell += text[++i];
            else quoted = false;
        } else if (c == '"' && cell.empty()) {
            quoted = true;
        } else if (c == delimiter) {
            rows.back().emplace_back();
        } else if (c == '\n') {
            rows.emplace_back(1);
        } else if (c != '\r') {
            cell += c;
        }
    }
    return rows;
}

/**
 * The editor for one cell. It belongs to a row id and a column, not to a place on
 * screen: rows may move or change while it is open.
 */
class CellEditor {
public:
    enum class Kind { Text, Options, Date };
    // what happened this frame. Commit means Result() is what the user wants
    enum class Outcome { Open, Commit, Cancel };

    bool Active() const { return m_active; }
    std::uint64_t RowId() const { return m_rowId; }
    int Column() const { return m_column; }
    bool Conflicted() const { return m_conflict; }
    const std::string& Result() const { return m_buffer; }
    const std::string& Theirs() const { return m_theirs; }
    int MoveRows() const { return m_moveRows; } // after Enter or Tab
    int MoveColumns() const { return m_moveColumns; }

    // typed: what the user already typed to start editing, replacing the value
    void Start(std::uint64_t rowId, int column, Kind kind, std::string_view value, bool null,
               const std::string* typed, const std::vector<std::string>* options, bool nullable) {
        m_active = true;
        m_rowId = rowId;
        m_column = column;
        m_original = null ? std::string() : std::string(value);
        m_originalNull = null;
        m_buffer = typed ? *typed : m_original;
        m_typed = typed != nullptr;
        m_options = options ? *options : std::vector<std::string>();
        m_nullable = nullable;
        m_conflict = false;
        m_theirs.clear();
        m_started = false;
        m_activated = false;
        m_setNull = false;
        m_moveRows = m_moveColumns = 0;
        // long and multi-line values get a box of their own
        m_kind = kind;
        m_box = kind != Kind::Text || m_buffer.size() > 80 || m_buffer.find('\n') != std::string::npos;
        if (kind == Kind::Date) ReadDate();
    }

    void Stop() { m_active = false; }

    // the value the data holds now: a change under the editor is a conflict
    void Observe(std::string_view value, bool null) {
        m_conflict = null != m_originalNull || (!null && value != m_original);
        if (m_conflict) m_theirs = null ? "NULL" : std::string(value);
        m_current = null ? std::string() : std::string(value);
        m_currentNull = null;
    }

    bool SetsNull() const { return m_setNull; }
    // false when committing would write nothing new
    bool Changes() const {
        if (m_setNull) return !m_currentNull;
        if (m_buffer == m_original) return false; // untouched: whatever is there now stays
        return m_currentNull || m_buffer != m_current;
    }

    // draws the editor in the current table cell
    Outcome Draw() {
        const Outcome outcome = m_box ? DrawBox() : DrawInline();
        m_started = true;
        return outcome;
    }

private:
    Outcome DrawInline() {
        // characters typed before the field has the keyboard would be lost
        if (!m_activated && m_typed) TakeTypedCharacters();
        if (!m_activated) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
        const bool entered = ImGui::InputText("##celledit", &m_buffer, InputFlags(), CursorToEnd, this);
        ImGui::PopStyleVar();
        const bool active = ImGui::IsItemActive();

        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) return Outcome::Cancel;
        if (entered) {
            m_moveRows = 1;
            return Outcome::Commit;
        }
        if (active && ImGui::IsKeyPressed(ImGuiKey_Tab, false)) {
            m_moveColumns = ImGui::GetIO().KeyShift ? -1 : 1;
            ImGui::ClearActiveID();
            return Outcome::Commit;
        }
        if (m_activated && !active) return Outcome::Commit; // clicked elsewhere
        m_activated = m_activated || active;
        return Outcome::Open;
    }

    Outcome DrawBox() {
        const std::string_view first = std::string_view(m_buffer).substr(0, m_buffer.find('\n')).substr(0, 512);
        ImGui::TextUnformatted(first.data(), first.data() + first.size());
        const ImVec2 below(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
        if (!m_started) ImGui::OpenPopup("##cellbox");
        ImGui::SetNextWindowPos(below, ImGuiCond_Appearing);
        if (!ImGui::BeginPopup("##cellbox")) {
            // dismissed by a click outside: a list was abandoned, typed text was not
            return m_kind == Kind::Options ? Outcome::Cancel : Outcome::Commit;
        }
        Outcome outcome = Outcome::Open;
        if (m_kind == Kind::Options) {
            for (const std::string& option : m_options) {
                if (ImGui::Selectable(option.c_str(), option == m_buffer)) {
                    m_buffer = option;
                    outcome = Outcome::Commit;
                }
            }
        } else if (m_kind == Kind::Date) {
            outcome = DrawCalendar();
        } else {
            if (!m_activated) ImGui::SetKeyboardFocusHere();
            ImGui::InputTextMultiline("##celltext", &m_buffer, ImVec2(360.0f, ImGui::GetTextLineHeight() * 8),
                                      ImGuiInputTextFlags_CtrlEnterForNewLine);
            m_activated = m_activated || ImGui::IsItemActive();
            const bool ctrl = ImGui::GetIO().KeyCtrl;
            if (ImGui::Button("Save") || (ctrl && ImGui::IsKeyPressed(ImGuiKey_Enter, false))) {
                outcome = Outcome::Commit;
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) outcome = Outcome::Cancel;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) outcome = Outcome::Cancel;
        if (outcome != Outcome::Open) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return outcome;
    }

    ImGuiInputTextFlags InputFlags() const {
        return ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways;
    }

    // typing to start an edit must not be overwritten by the select-all of a new field
    static int CursorToEnd(ImGuiInputTextCallbackData* data) {
        CellEditor& editor = *static_cast<CellEditor*>(data->UserData);
        if (editor.m_typed && !editor.m_activated) {
            data->CursorPos = data->SelectionStart = data->SelectionEnd = data->BufTextLen;
        }
        return 0;
    }

    void TakeTypedCharacters() {
        ImGuiIO& io = ImGui::GetIO();
        for (const ImWchar c : io.InputQueueCharacters) {
            if (c < 32 || c == 127) continue;
            char utf8[5] = {};
            ImTextCharToUtf8(utf8, c);
            m_buffer += utf8;
        }
        io.InputQueueCharacters.resize(0);
    }

    // YYYY-MM-DD, then anything, which is kept
    void ReadDate() {
        using namespace std::chrono;
        int year = 0;
        unsigned month = 0, day = 0;
        int used = 0;
        if (std::sscanf(m_buffer.c_str(), "%d-%u-%u%n", &year, &month, &day, &used) == 3 &&
            year_month_day(std::chrono::year(year), std::chrono::month(month), std::chrono::day(day)).ok()) {
            m_year = year;
            m_month = month;
            m_suffix = m_buffer.substr(used);
        } else {
            const year_month_day today{floor<days>(system_clock::now())};
            m_year = static_cast<int>(today.year());
            m_month = static_cast<unsigned>(today.month());
            m_suffix.clear();
        }
    }

    Outcome DrawCalendar() {
        using namespace std::chrono;
        Outcome outcome = Outcome::Open;
        if (ImGui::ArrowButton("##previous", ImGuiDir_Left) && --m_month == 0) m_month = 12, --m_year;
        ImGui::SameLine();
        ImGui::Text("%04d-%02u", m_year, m_month);
        ImGui::SameLine();
        if (ImGui::ArrowButton("##next", ImGuiDir_Right) && ++m_month == 13) m_month = 1, ++m_year;

        const year_month_day first{std::chrono::year(m_year) / std::chrono::month(m_month) / 1};
        const unsigned lead = weekday(sys_days(first)).iso_encoding() - 1; // monday first
        const unsigned count = static_cast<unsigned>(
            year_month_day_last(first.year(), month_day_last(first.month())).day());
        const float side = ImGui::GetFrameHeight() * 1.3f;
        for (unsigned cell = 0; cell < lead + count; ++cell) {
            if (cell % 7) ImGui::SameLine();
            if (cell < lead) {
                ImGui::Dummy(ImVec2(side, ImGui::GetFrameHeight()));
                continue;
            }
            char label[8], value[40];
            std::snprintf(label, sizeof(label), "%u", cell - lead + 1);
            std::snprintf(value, sizeof(value), "%04d-%02u-%02u", m_year, m_month, cell - lead + 1);
            if (ImGui::Button(label, ImVec2(side, 0))) {
                m_buffer = value + m_suffix;
                outcome = Outcome::Commit;
            }
        }
        if (m_nullable && ImGui::Button("Set NULL")) {
            m_setNull = true;
            outcome = Outcome::Commit;
        }
        return outcome;
    }

    bool m_active = false;
    std::uint64_t m_rowId = 0;
    int m_column = -1;
    Kind m_kind = Kind::Text;
    bool m_box = false;
    std::string m_original, m_current, m_buffer, m_theirs, m_suffix;
    bool m_originalNull = false, m_currentNull = false;
    std::vector<std::string> m_options;
    bool m_nullable = false;
    bool m_typed = false, m_started = false, m_activated = false, m_conflict = false, m_setNull = false;
    int m_moveRows = 0, m_moveColumns = 0;
    int m_year = 2000;
    unsigned m_month = 1;
};

} // namespace db
