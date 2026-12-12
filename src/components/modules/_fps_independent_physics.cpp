#include "std_include.hpp"

// Experimental stock-CoD4 1.7 port of COD4QOL's command-timing path.
// This intentionally excludes interpolation and auto-bhop.
namespace components
{
    namespace
    {
        constexpr uintptr_t kCLCreateNewCommands = 0x463E00;
        constexpr uintptr_t kComMaxFpsReference = 0x1476EF8;
        constexpr int kMaxDrift = 500;
        constexpr int kMaxLead = 100;
        constexpr int kMaxSteps = 32;

        using create_new_commands_fn = void(__thiscall*)(void*);
        create_new_commands_fn original_create_new_commands = nullptr;
        game::dvar_s* dvar_enabled = nullptr;
        game::dvar_s* dvar_render_fps = nullptr;

        int game_time_tracker = 0;
        int pending_buttons = 0;
        int physics_delta = 0;
        int physics_realtime = 0;
        int last_snapshot = 0;
        int pending_walk_adjustment = 0;
        int walk_realtime = 0;
        int walk_base_snapshot = 0;
        int walk_base_realtime = 0;
        int previous_angles[3] = {};

        game::usercmd_s* user_command(int number)
        {
            return &game::clients->cmds[number & 0x7F];
        }

        void emit_physics_commands(int slot, const game::usercmd_s& previous)
        {
            auto* max_fps = game::Dvar_FindVar("com_maxfps");
            int physics_rate = max_fps ? max_fps->current.integer : 125;
            if (physics_rate < 1) physics_rate = 1;
            int period = 1000 / physics_rate;
            if (period < 1) period = 1;

            game::usercmd_s cmd = *user_command(slot);
            cmd.buttons |= pending_buttons;
            const int elapsed = cmd.serverTime - game_time_tracker;
            if (!game_time_tracker || elapsed < -kMaxLead || elapsed > kMaxDrift)
            {
                game_time_tracker = cmd.serverTime;
                pending_walk_adjustment = 0;
                physics_delta = game::clients->serverTimeDelta;
                physics_realtime = cmd.serverTime - physics_delta;
                last_snapshot = game::clients->snap.serverTime;
                walk_realtime = physics_realtime;
                walk_base_snapshot = last_snapshot;
                walk_base_realtime = physics_realtime;
                std::copy_n(cmd.angles, 3, previous_angles);
            }

            const int client_realtime = cmd.serverTime - game::clients->serverTimeDelta;
            const int snapshot_time = game::clients->snap.serverTime;
            if (snapshot_time != last_snapshot)
            {
                const int interval = snapshot_time - last_snapshot;
                last_snapshot = snapshot_time;
                if (interval > 0 && interval <= 500)
                {
                    const int target = walk_base_realtime + (snapshot_time - walk_base_snapshot);
                    while (walk_realtime + period <= target) walk_realtime += period;
                    const int ideal = snapshot_time - walk_realtime - interval - 5;
                    if (ideal > physics_delta) pending_walk_adjustment = 1;
                    else if (ideal < physics_delta) pending_walk_adjustment = -1;
                }
            }

            int widths[kMaxSteps] = {};
            int steps = 0;
            int span = 0;
            while (steps < kMaxSteps)
            {
                const bool walk_due = pending_walk_adjustment != 0;
                const int adjust = (walk_due && period + pending_walk_adjustment >= 1) ? pending_walk_adjustment : 0;
                const int width = period + adjust;
                if (physics_realtime + period > client_realtime) break;
                physics_realtime += period;
                if (walk_due) { physics_delta += adjust; pending_walk_adjustment = 0; }
                widths[steps++] = width;
                span += width;
            }

            if (steps <= 0)
            {
                pending_buttons = cmd.buttons;
                game::usercmd_s fallback = previous;
                std::copy_n(cmd.angles, 3, fallback.angles);
                *user_command(slot) = fallback;
                game::clients->cmdNumber = slot - 1;
                return;
            }

            pending_buttons = 0;
            int at = 0;
            for (int i = 0; i < steps; ++i)
            {
                at += widths[i];
                game::usercmd_s& out = *user_command(slot + i);
                out = cmd;
                out.serverTime = game_time_tracker + at;
                constexpr int sprint = 0x2;
                constexpr int stance = 0x100 | 0x200;
                if (i != steps - 1 && (out.buttons & sprint) && (out.buttons & stance)) out.buttons &= ~sprint;
                for (int axis = 0; axis < 3; ++axis)
                {
                    const auto from = static_cast<int16_t>(previous_angles[axis]);
                    const auto delta = static_cast<int16_t>(cmd.angles[axis] - previous_angles[axis]);
                    out.angles[axis] = static_cast<uint16_t>(from + delta * at / span);
                }
            }
            game_time_tracker += span;
            std::copy_n(cmd.angles, 3, previous_angles);
            game::clients->cmdNumber = slot + steps - 1;
        }

        void __fastcall hooked_create_new_commands(void* self, void*)
        {
            // Preserve stock render cap while independent physics is off.
            auto** frame_limit_dvar = reinterpret_cast<game::dvar_s**>(kComMaxFpsReference);
            auto* com_maxfps = game::Dvar_FindVar("com_maxfps");
            if (frame_limit_dvar && com_maxfps)
                *frame_limit_dvar = (dvar_enabled && dvar_enabled->current.enabled && dvar_render_fps)
                    ? dvar_render_fps : com_maxfps;

            const int slot = game::clients->cmdNumber + 1;
            const game::usercmd_s previous = *user_command(slot);
            original_create_new_commands(self);
            if (!dvar_enabled || !dvar_enabled->current.enabled)
            {
                game_time_tracker = 0;
                pending_buttons = 0;
                return;
            }
            // Offline-only first pass. Do not alter demo playback or network sessions.
            auto* cl_ingame = game::Dvar_FindVar("cl_ingame");
            if (!cl_ingame || !cl_ingame->current.enabled || game::clc.demoplaying)
            {
                game_time_tracker = 0;
                pending_buttons = 0;
                return;
            }
            if (game::clients->cmdNumber == slot)
                emit_physics_commands(slot, previous);
        }
    }

    _fps_independent_physics::_fps_independent_physics()
    {
        dvar_enabled = game::Dvar_RegisterBool("fps_independent_physics",
            "Experimental FPS-independent physics command timing (offline testing only).", 0, game::dvar_flags::saved);
        dvar_render_fps = game::Dvar_RegisterInt("fps_independent_render_fps",
            "Rendering FPS cap while independent physics is enabled.", 0, 0, 1000, game::dvar_flags::saved);

        if (MH_CreateHook(reinterpret_cast<void*>(kCLCreateNewCommands),
            reinterpret_cast<void*>(&hooked_create_new_commands),
            reinterpret_cast<void**>(&original_create_new_commands)) != MH_OK)
        {
            game::Com_PrintMessage(0, "^1fps_independent_physics: failed to install command hook.\n", 0);
        }
        else
        {
            game::Com_PrintMessage(0, "^3fps_independent_physics: experimental hook installed; disabled by default.\n", 0);
        }
    }
}
