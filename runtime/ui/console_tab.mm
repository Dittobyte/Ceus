// F1 command line. Only the render thread touches ImGui or the history.
// Replies can arrive on any thread, even after the tab closes.
#include <algorithm>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include "imgui.h"
#include "imgui_internal.h"
#include "osk.h"
#include "console.h"

extern "C" void console_quit(void);

namespace {
enum Kind { Output, Prompt, Error, Cheat, Hint };
struct Line { Kind kind; std::string text; };
std::mutex lock;
std::deque<Line> incoming, lines;
std::vector<std::string> history;
std::string draft;
int cursor = -1;

void print(Kind kind, std::string s) {
    std::lock_guard<std::mutex> guard(lock);
    if (incoming.size() == 256) incoming.pop_front();
    incoming.push_back({kind, std::move(s)});
}

void describe(const ConsoleCommand *d) {
    std::string usage = d->name;
    if (*d->args) usage += std::string(" ") + d->args;
    bool cheat = (d->flags & CONSOLE_CHEAT) != 0;
    print(cheat ? Cheat : Output, (cheat ? "[Cheat]  " : "") + usage + "    " + d->help);
}

void reply(void *user, bool ok, const char *text) {
    if (!ok) { print(Error, text); return; }
    if (user) { console_quit(); return; }
    // Unquote strings, lay out object fields and keep nested lists together.
    std::string result;
    std::vector<char> buf(strlen(text) + 1);
    int depth = 0;
    while (*text && result.size() < CONSOLE_RESULT) {
        if (*text == '"' && console_string(&text, buf.data(), buf.size())) { result += buf.data(); continue; }
        char ch = *text++;
        if (ch == '{' || ch == '[') depth++;
        if (ch == '}' || ch == ']') depth--;
        if (ch == '{' || ch == '}') continue;
        if (ch == ',') result += depth == 1 ? "     " : ", ";
        else if (ch == ':') result += " = ";
        else result += ch;
    }
    if (*text) result += " ... (use a smaller batch to see more)";
    print(Output, result.empty() ? "(empty)" : result);
}

void submit(std::string s) {
    s.erase(0, s.find_first_not_of(" \t"));
    s.erase(s.find_last_not_of(" \t") + 1);
    if (s.empty()) return;
    if (history.empty() || history.back() != s) history.push_back(s);
    if (history.size() > 64) history.erase(history.begin());
    cursor = -1;
    print(Prompt, "> " + s);
    if (s == "help" || s.compare(0, 5, "help ") == 0) {
        bool found = false;
        for (unsigned i = 0; const ConsoleCommand *d = console_command(i); i++)
            if (s == "help" || s.substr(5) == d->name) { describe(d); found = true; }
        if (found) return;
    }
    static int quitting;
    console_submit(s.c_str(), reply, s == "quit" ? &quitting : nullptr);
}

int edit(ImGuiInputTextCallbackData *d) {
    std::string next;
    if (d->EventFlag == ImGuiInputTextFlags_CallbackHistory) {
        if (history.empty()) return 0;
        if (cursor < 0) { cursor = (int)history.size(); draft = d->Buf; }
        cursor = std::clamp(cursor + (d->EventKey == ImGuiKey_UpArrow ? -1 : 1), 0, (int)history.size());
        next = cursor == (int)history.size() ? draft : history[cursor];
    } else {
        std::string matches;
        int n = 0;
        for (unsigned i = 0; const ConsoleCommand *cmd = console_command(i); i++) {
            if (strncmp(cmd->name, d->Buf, d->BufTextLen)) continue;
            if (!n++) next = cmd->name;
            else while (strncmp(next.c_str(), cmd->name, next.size())) next.pop_back();
            if (!matches.empty()) matches += "    ";
            matches += cmd->name;
        }
        if (!n) { print(Error, "No matches. Type help to see all commands."); return 0; }
        if (n == 1) next += ' ';
        else print(Hint, matches);
    }
    d->DeleteChars(0, d->BufTextLen);
    d->InsertChars(0, next.c_str());
    return 0;
}
} // namespace

extern "C" void console_tab_draw(float scale) {
    static char filter[128], input[CONSOLE_LINE];
    static bool first = true, refocus = false;
    if (first) {
        first = false;
        const char *focus = getenv("CEUS_FIELD_FOCUS");
        refocus = focus && !strcmp(focus, "##command:1:edit");
        print(Hint, "Tab completes a command. Up and Down recall previous commands.");
        print(Hint, "Cheats change your game. Save before you use them.");
        submit("help");
    }
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.42f);
    ui_input_text("##filter", filter, sizeof filter, 0, "Filter output");
    ImGui::SameLine();
    bool copy = ImGui::Button("Copy");
    ImGui::SameLine();
    bool clear = ImGui::Button("Clear");
    ImGui::SameLine();
    if (ImGui::Button("Help")) submit("help");

    bool changed;
    {
        std::lock_guard<std::mutex> guard(lock);
        changed = !incoming.empty();
        while (!incoming.empty()) {
            lines.push_back(std::move(incoming.front()));
            incoming.pop_front();
            if (lines.size() > 256) lines.pop_front();
        }
    }
    if (clear) lines.clear();
    std::string clipboard;
    ImGui::BeginChild("##output", ImVec2(0, -ImGui::GetFrameHeightWithSpacing()), ImGuiChildFlags_Borders);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 4 * scale));
    ImGui::PushTextWrapPos(0);
    for (auto &line : lines) {
        if (*filter && !ImStristr(line.text.c_str(), nullptr, filter, nullptr)) continue;
        if (copy) clipboard += line.text + "\n";
        ImVec4 color = line.kind == Error ? ImVec4(1, .46f, .42f, 1) :
                       line.kind == Cheat ? ImVec4(1, .72f, .32f, 1) :
                       line.kind == Prompt ? ImVec4(.41f, .88f, .82f, 1) :
                       ImGui::GetStyleColorVec4(line.kind == Hint ? ImGuiCol_TextDisabled : ImGuiCol_Text);
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(line.text.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopTextWrapPos();
    ImGui::PopStyleVar();
    if (changed && !ImGui::IsWindowAppearing()) ImGui::SetScrollHereY(1);
    ImGui::EndChild();
    if (copy) ImGui::SetClipboardText(clipboard.c_str());

    if (refocus) ImGui::SetKeyboardFocusHere();
    refocus = false;
    ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Run").x - ImGui::GetStyle().FramePadding.x * 2 - ImGui::GetStyle().ItemSpacing.x);
    const char *label = "##command", *hint = "Enter a command";
    bool pad = GImGui->NavInputSource == ImGuiInputSource_Gamepad || osk_is_open();
    bool enter = pad ? ui_input_text(label, input, sizeof input, ImGuiInputTextFlags_EnterReturnsTrue, hint)
                     : ImGui::InputTextWithHint(label, hint, input, sizeof input, ImGuiInputTextFlags_EnterReturnsTrue |
                           ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackCompletion, edit);
    ImGui::SameLine();
    if (ImGui::Button("Run") || enter) {
        submit(input);
        input[0] = 0;
        refocus = !pad;
    }
}
