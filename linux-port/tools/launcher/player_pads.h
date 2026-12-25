// Launcher Controls section "Player controllers": which device each local player uses (tools/common/pad_assign.h).
// Controllers are only open while the section is on screen and the game is not running.
#pragma once
#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "../common/pad_assign.h"

namespace dcp {

class PlayerPads {
public:
    // Call when the section is not drawn this frame (other page, game running).
    void close() {
        if (!ready_) return;
        for (SDL_Gamepad* g : pads_) SDL_CloseGamepad(g);
        pads_.clear(), ids_.clear(), devs_.clear();
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        ready_ = false;
    }

    // mappings = gamepad_mappings.txt (Controller setup), so the list matches what the game sees. True = a choice changed.
    bool draw(padassign::Choice players[padassign::kPlayers], const std::string& mappings, bool game_running,
              float scale, const ImVec4& dim, const ImVec4& lit, const ImVec4& warn) {
        namespace pa = padassign;
        ImGui::SeparatorText("Player controllers");
        if (game_running) close();
        else open(mappings);
        if (ready_) scan();
        const pa::Slots slots = pa::resolve(players, devs_);
        const std::vector<pa::Choice> before(players, players + pa::kPlayers);
        // Identify: the player whose controller has a button or stick pressed lights up.
        int active_dev = -1;
        for (int d = 0; d < int(pads_.size()) && active_dev < 0; ++d)
            if (pressed(pads_[d])) active_dev = d;
        ImGui::BeginDisabled(game_running);
        const float column = ImGui::GetContentRegionAvail().x * 0.5f, gap = ImGui::GetStyle().ItemSpacing.x;
        const float half = column + ImGui::GetStyle().WindowPadding.x;
        const float room = column - ImGui::CalcTextSize("Player 4").x - 2 * gap;  // a small window: narrower boxes
        const float width = room < 300 * scale ? room : 300 * scale;
        for (int p = 0; p < pa::kPlayers; ++p) {
            if (p % 2) ImGui::SameLine(half);
            ImGui::PushID(p);
            ImGui::AlignTextToFramePadding();
            const bool on = active_dev >= 0 && slots.pad[p] == active_dev;
            ImGui::TextColored(on ? lit : ImGui::GetStyleColorVec4(ImGuiCol_Text), "Player %d", p + 1);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(width);
            const pa::Choice& c = players[p];
            std::string preview;
            if (c.kind == pa::Kind::Keyboard) preview = "Keyboard + mouse";
            else if (c.kind == pa::Kind::None) preview = "None";
            else if (c.kind == pa::Kind::Pad && !slots.missing[p]) preview = label(slots.pad[p]);
            else if (c.kind == pa::Kind::Pad) preview = c.name + " (not connected)";
            else {  // Auto: show what the player gets now
                std::string now = slots.keyboard == p ? "keyboard + mouse" : "";
                if (slots.pad[p] >= 0) now += (now.empty() ? "" : " + ") + label(slots.pad[p]);
                preview = "Auto: " + (now.empty() ? std::string("no controller") : now);
            }
            if (ImGui::BeginCombo("##dev", preview.c_str())) {
                if (ImGui::Selectable("Auto", c.kind == pa::Kind::Auto)) pa::assign(players, p, pa::Choice{});
                pa::Choice kb;
                kb.kind = pa::Kind::Keyboard;
                if (ImGui::Selectable("Keyboard + mouse", c.kind == pa::Kind::Keyboard)) pa::assign(players, p, kb);
                pa::Choice none;
                none.kind = pa::Kind::None;
                if (p > 0 && ImGui::Selectable("None", c.kind == pa::Kind::None)) pa::assign(players, p, none);
                for (int d = 0; d < int(devs_.size()); ++d) {
                    const bool mine = c.kind == pa::Kind::Pad && !slots.missing[p] && slots.pad[p] == d;
                    const std::string text = label(d) + "##" + std::to_string(d);
                    if (d == active_dev) ImGui::PushStyleColor(ImGuiCol_Text, lit);
                    // Moving a resolved controller: re-point every saved choice at what is connected now first.
                    if (ImGui::Selectable(text.c_str(), mine)) pin(players, slots), pa::assign(players, p, pa::choice_for(devs_, d));
                    if (d == active_dev) ImGui::PopStyleColor();
                }
                if (c.kind == pa::Kind::Pad && slots.missing[p])
                    ImGui::Selectable((c.name + " (not connected)").c_str(), true);
                ImGui::EndCombo();
            }
            if (c.kind == pa::Kind::Pad && slots.missing[p] && ImGui::IsItemHovered())
                ImGui::SetTooltip("Saved: %s (not connected).\nUntil it is plugged in, this player is on Auto.", c.name.c_str());
            ImGui::PopID();
        }
        ImGui::EndDisabled();
        if (game_running) ImGui::TextColored(dim, "Controllers can be chosen when the game is closed.");
        else if (slots.pad[0] < 0 && slots.keyboard != 0)
            ImGui::TextColored(warn, "Player 1 has nothing to play with. Connect a controller, or give Player 1 the keyboard.");
        else if (active_dev >= 0) ImGui::TextColored(lit, "Pressed: %s", label(active_dev).c_str());
        else if (!message_.empty()) ImGui::TextColored(dim, "%s", message_.c_str());
        else
            ImGui::TextColored(dim, devs_.empty() ? "No controller found. Auto: keyboard + mouse and the first controller are Player 1."
                                                  : "Press a button on a controller to see which one it is. Used from the next game start.");
        return !std::equal(before.begin(), before.end(), players);
    }

private:
    void open(const std::string& mappings) {
        if (ready_ || failed_) return;
        ready_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
        failed_ = !ready_;
        message_ = ready_ ? "" : std::string("Controllers are unavailable: ") + SDL_GetError();
        if (ready_ && std::ifstream(mappings)) SDL_AddGamepadMappingsFromFile(mappings.c_str());
    }

    // Same list and order as the game (dcp_run sdl_input.cpp rescan).
    void scan() {
        SDL_UpdateGamepads();
        int n = 0;
        SDL_JoystickID* ids = SDL_GetGamepads(&n);
        std::vector<SDL_Gamepad*> pads;
        std::vector<SDL_JoystickID> held;
        std::vector<padassign::Device> devs;
        for (int i = 0; i < n && pads.size() < 16; ++i) {
            SDL_Gamepad* g = nullptr;
            for (size_t k = 0; k < ids_.size(); ++k)
                if (ids_[k] == ids[i]) g = pads_[k];
            if (!g) g = SDL_OpenGamepad(ids[i]);  // our own reference, whoever else has it open
            if (!g) continue;
            held.push_back(ids[i]);
            char guid[33] = {};
            SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[i]), guid, sizeof guid);
            const char* name = SDL_GetGamepadName(g);
            pads.push_back(g);
            devs.push_back({guid, SDL_GetGamepadVendor(g), SDL_GetGamepadProduct(g), name ? name : "Controller"});
        }
        SDL_free(ids);
        for (SDL_Gamepad* g : pads_) {  // unplugged
            bool keep = false;
            for (SDL_Gamepad* k : pads) keep = keep || k == g;
            if (!keep) SDL_CloseGamepad(g);
        }
        pads_ = pads, ids_ = held, devs_ = devs;
    }

    static bool pressed(SDL_Gamepad* g) {
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; ++b)
            if (SDL_GetGamepadButton(g, SDL_GamepadButton(b))) return true;
        for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
            if (std::abs(int(SDL_GetGamepadAxis(g, SDL_GamepadAxis(a)))) > 16000) return true;
        return false;
    }

    // "Name", or "Name (2)" for the second of two identical controllers.
    std::string label(int d) const {
        int same = 0;
        for (const padassign::Device& o : devs_) same += o.guid == devs_[d].guid;
        return same > 1 ? devs_[d].name + " (" + std::to_string(padassign::ordinal_of(devs_, d)) + ")" : devs_[d].name;
    }

    // Saved controllers that resolved to a connected one (maybe by model, or at another position) become that one.
    void pin(padassign::Choice players[padassign::kPlayers], const padassign::Slots& slots) const {
        for (int i = 0; i < padassign::kPlayers; ++i)
            if (players[i].kind == padassign::Kind::Pad && !slots.missing[i]) players[i] = padassign::choice_for(devs_, slots.pad[i]);
    }

    std::vector<SDL_Gamepad*> pads_;
    std::vector<SDL_JoystickID> ids_;  // of pads_
    std::vector<padassign::Device> devs_;
    std::string message_;
    bool ready_ = false, failed_ = false;
};

}  // namespace dcp
