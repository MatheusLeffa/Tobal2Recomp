/*
 * Tobal 2: Battle pause menu (Resume / Title Screen).
 *
 * In the original game, pressing Start during a Tournament, VS or Quest battle
 * calls func_800191EC (0x800191EC in SLPM_860.33), which pauses gameplay and
 * blinks "PAUSE" on screen with no menu options (only Replay playback inside
 * Options, where *(u8*)0x800F8BC4 == 2, showed a small menu).
 *
 * This override hooks 0x800191EC (guarded by its first four MIPS instruction
 * words) while a real battle is paused (*(u32*)0x800F84EC & 4, and
 * *(u8*)0x800F8BC4 == 0). Entering pause and Replay playback decline to the
 * original function untouched.
 *
 * All state lives in the game's own RAM (pause flags at 0x800F84EC, cursor
 * byte at (*(u32*)0x800F90FC) + 51, primitive buffer at 0x800F8528, ordering
 * table at 0x800F9350), and all rendering/audio uses the game's own routines:
 *   - 0x80015AD8: D-Pad Up/Down cursor step + cursor SFX (0x9C)
 *   - 0x80062424: sound effects (0x9B unpause, 0x9D confirm)
 *   - 0x80019448: Square's built-in clean return to Title Screen (state 2)
 *   - 0x80059B7C / 0x80029954: resident battle HUD Latin font (present in
 *     VRAM in both Japanese and English modes)
 *   - 0x80021E60: menu arrow sprite (0x1E)
 *   - 0x800AEE00 / 0x80020244: translucent menu panel & highlight bar
 */
#include "cpu_state.h"
#include "func_override.h"
#include "mod_plugins.h"

#include <stdint.h>

#define ADDR_PAUSE_FUNC       0x800191ECu
#define ADDR_CURSOR_STEP      0x80015AD8u
#define ADDR_RETURN_TO_TITLE  0x80019448u
#define ADDR_SOUND_SYNC       0x80061698u
#define ADDR_PLAY_SFX         0x80062424u
#define ADDR_DRAW_QUEST_STATS 0x80056C44u
#define ADDR_DRAW_STR_CENTER  0x80059B7Cu
#define ADDR_DRAW_STR_LEFT    0x80029954u
#define ADDR_DRAW_ARROW       0x80021E60u
#define ADDR_ADD_PRIM         0x800AEE00u
#define ADDR_ADD_DR_MODE      0x80020244u

#define RAM_PAUSE_FLAGS       0x800F84ECu
#define RAM_STR_PAUSE         0x800F84DCu
#define RAM_PRIM_PTR          0x800F8528u
#define RAM_SPRITE_RGB        0x800F85C0u
#define RAM_UNPAUSE_A         0x800F8900u
#define RAM_UNPAUSE_B         0x800F8978u
#define RAM_SUBMODE           0x800F8BC4u
#define RAM_BATTLE_CTX_PTR    0x800F90FCu
#define RAM_CURSOR_X          0x800F9180u
#define RAM_CURSOR_Y          0x800F9188u
#define RAM_OT_BASE           0x800F9350u
#define RAM_OT_TEXT_SLOT      0x800F93B8u
#define RAM_QUEST_FIGHTER_P1  0x80126567u
#define RAM_QUEST_FIGHTER_P2  0x801287AFu
#define RAM_PAD1_TRIG         0x80128872u
#define RAM_PAD2_TRIG         0x8012888Au

/* Confirm with Start (0x0800) or any face button (0x00F0), matching the
 * game's own Title Screen menu (0x800155D4) so both Japanese (Circle) and
 * Western/PC (Cross / Start) muscle memory work naturally. */
#define PAD_CONFIRM_MASK      0x08F0u

/* First four MIPS words of func_800191EC in SLPM_860.33 (identical in JA/EN). */
static const uint32_t k_pause_guard[4] = {
    0x93830F3Cu, /* lbu   $v1, 3900($gp) */
    0x27BDFFE0u, /* addiu $sp, $sp, -32  */
    0xAFB00010u, /* sw    $s0, 16($sp)   */
    0x00008021u, /* addu  $s0, $zero, $zero */
};

static void write_guest_cstr(CPUState* cpu, uint32_t addr, const char* s) {
    for (uint32_t i = 0;; ++i) {
        const uint8_t ch = (uint8_t)s[i];
        cpu->write_byte(addr + i, ch);
        if (ch == 0u) break;
    }
}

/* Allocate and prepend a semi-transparent POLY_F4 quad to `ot_slot`, matching
 * the title menu box builder in func_80053298 (0x800533B4..0x80053580). */
static void add_translucent_quad(CPUState* cpu, uint32_t ret_ra,
                                 uint32_t ot_slot, int16_t x0, int16_t y0,
                                 int16_t x1, int16_t y1, uint8_t r, uint8_t g,
                                 uint8_t b) {
    const uint32_t prim = cpu->read_word(RAM_PRIM_PTR);
    if ((prim & 0xFF000000u) != 0x80000000u) return;

    const uint32_t xy0 = ((uint32_t)(uint16_t)y0 << 16) | (uint16_t)x0;
    const uint32_t xy1 = ((uint32_t)(uint16_t)y0 << 16) | (uint16_t)x1;
    const uint32_t xy2 = ((uint32_t)(uint16_t)y1 << 16) | (uint16_t)x0;
    const uint32_t xy3 = ((uint32_t)(uint16_t)y1 << 16) | (uint16_t)x1;
    const uint32_t rgb_cmd =
        (0x2Au << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8) | (uint32_t)r;

    cpu->write_word(prim + 0u, 0x05000000u);
    cpu->write_word(prim + 4u, rgb_cmd);
    cpu->write_word(prim + 8u, xy0);
    cpu->write_word(prim + 12u, xy1);
    cpu->write_word(prim + 16u, xy2);
    cpu->write_word(prim + 20u, xy3);
    cpu->write_word(RAM_PRIM_PTR, prim + 24u);

    (void)psx_mod_call_guest(cpu, ADDR_ADD_PRIM, ret_ra, ot_slot, prim, 0u, 0u);
}

static int pause_menu_override(CPUState* cpu) {
    uint32_t pause_flags = cpu->read_word(RAM_PAUSE_FLAGS);
    /* Not currently paused: let the stock function detect Start and enter pause. */
    if ((pause_flags & 4u) == 0u) return 0;

    /* Replay / demo playback inside Options already has its own menu. */
    if (cpu->read_byte(RAM_SUBMODE) != 0u) return 0;

    const uint32_t gp = cpu->gpr[28];
    const uint32_t ret_ra = cpu->gpr[31];
    const uint8_t human_mask = cpu->read_byte(gp + 3900u);

    uint16_t pressed = 0u;
    if (human_mask & 1u) pressed |= cpu->read_half(RAM_PAD1_TRIG);
    if (human_mask & 2u) pressed |= cpu->read_half(RAM_PAD2_TRIG);

    const uint8_t quest_p1 = cpu->read_byte(RAM_QUEST_FIGHTER_P1);
    const uint8_t quest_p2 = cpu->read_byte(RAM_QUEST_FIGHTER_P2);

    (void)psx_mod_call_guest(cpu, ADDR_SOUND_SYNC, ret_ra, 0u, 0u, 0u, 0u);

    const uint32_t ctx = cpu->read_word(RAM_BATTLE_CTX_PTR);
    uint8_t cursor = cpu->read_byte(ctx + 51u);
    if (cursor > 1u) cursor = 0u;

    /* Up/Down navigation (wraps 0..1 and plays cursor SFX 0x9C). */
    cursor = (uint8_t)psx_mod_call_guest(cpu, ADDR_CURSOR_STEP, ret_ra,
                                         pressed, cursor, 1u, 0u);
    cpu->write_byte(ctx + 51u, cursor);

    if ((pressed & PAD_CONFIRM_MASK) != 0u) {
        /* Clear trigger edges so confirming with Circle/Cross/Triangle/Square
         * cannot leak an attack, guard or Quest menu action onto the next frame. */
        cpu->write_half(RAM_PAD1_TRIG, 0u);
        cpu->write_half(RAM_PAD2_TRIG, 0u);

        if (cursor == 0u) {
            /* RESUME: clear pause bits and play unpause SFX (0x9B). */
            cpu->write_word(RAM_UNPAUSE_A, 1u);
            cpu->write_word(RAM_UNPAUSE_B, 1u);
            pause_flags = (cpu->read_word(RAM_PAUSE_FLAGS) & ~5u) | 2u;
            cpu->write_word(RAM_PAUSE_FLAGS, pause_flags);
            (void)psx_mod_call_guest(cpu, ADDR_PLAY_SFX, ret_ra, 0u, 0x9Bu, 0u, 0u);
            cpu->gpr[2] = 1u;
            return 1;
        }

        /* TITLE SCREEN: play confirm SFX (0x9D) and invoke the game's own
         * soft-reset-to-title routine (sets state = 2 and cleans up audio/Quest). */
        (void)psx_mod_call_guest(cpu, ADDR_PLAY_SFX, ret_ra, 0u, 0x9Du, 0u, 0u);
        (void)psx_mod_call_guest(cpu, ADDR_RETURN_TO_TITLE, ret_ra, 0u, 0u, 0u, 0u);
        cpu->gpr[2] = 1u;
        return 1;
    }

    /* --- Render the pause menu --- */
    const uint32_t ot_base = cpu->read_word(RAM_OT_BASE);
    const uint32_t ot_hud = ot_base + 160u;  /* OT[40]: HUD / Quest stats */
    const uint32_t ot_menu = ot_base + 164u; /* OT[41]: Pause panel & text */

    cpu->write_word(RAM_OT_TEXT_SLOT, ot_hud);
    if (quest_p1 != 0u)
        (void)psx_mod_call_guest(cpu, ADDR_DRAW_QUEST_STATS, ret_ra, 0u, 0u, 0u, 0u);
    if (quest_p2 != 0u)
        (void)psx_mod_call_guest(cpu, ADDR_DRAW_QUEST_STATS, ret_ra, 1u, 0u, 0u, 0u);

    /* Carve temporary scratch space on the MIPS stack for the menu strings.
     * 0x80029954 consumes the bytes synchronously into GPU sprite packets. */
    const uint32_t saved_sp = cpu->gpr[29];
    const uint32_t str_buf = (saved_sp - 32u) & ~3u;
    const uint32_t str_resume = str_buf;
    const uint32_t str_title = str_buf + 8u;
    write_guest_cstr(cpu, str_resume, "RESUME");
    write_guest_cstr(cpu, str_title, "TITLE SCREEN");
    cpu->gpr[29] = str_buf;

    /* AddPrim prepends to OT[41], so submit front-to-back (text -> highlight
     * bar -> dark panel -> DR_MODE) so the GPU draws back-to-front. */
    cpu->write_word(RAM_OT_TEXT_SLOT, ot_menu);

    /* Header: "PAUSE" in warm gold. */
    cpu->write_word(RAM_SPRITE_RGB, 0x0040B0D0u);
    (void)psx_mod_call_guest(cpu, ADDR_DRAW_STR_CENTER, ret_ra,
                             256u, 186u, RAM_STR_PAUSE, 0u);

    /* Option 0: "RESUME" (lime-gold highlight when selected, dimmed otherwise). */
    cpu->write_word(RAM_SPRITE_RGB,
                    (cursor == 0u) ? 0x0058D0A8u : 0x00585858u);
    (void)psx_mod_call_guest(cpu, ADDR_DRAW_STR_LEFT, ret_ra,
                             str_resume, 198u, 222u, 0u);

    /* Option 1: "TITLE SCREEN". */
    cpu->write_word(RAM_SPRITE_RGB,
                    (cursor == 1u) ? 0x0058D0A8u : 0x00585858u);
    (void)psx_mod_call_guest(cpu, ADDR_DRAW_STR_LEFT, ret_ra,
                             str_title, 198u, 250u, 0u);

    /* Restore neutral sprite modulation for the rest of the HUD. */
    cpu->write_word(RAM_SPRITE_RGB, 0x00808080u);

    /* Selection highlight bar and smoked-glass panel (same X bounds 152..360
     * and 166..346 as the game's title menu in func_80053298). */
    const int16_t bar_y0 = (int16_t)(218 + (int16_t)cursor * 28);
    const int16_t bar_y1 = (int16_t)(bar_y0 + 22);
    add_translucent_quad(cpu, ret_ra, ot_menu, 166, bar_y0, 346, bar_y1,
                         0x14u, 0x18u, 0x2Cu);
    add_translucent_quad(cpu, ret_ra, ot_menu, 152, 174, 360, 282,
                         0x10u, 0x10u, 0x10u);
    (void)psx_mod_call_guest(cpu, ADDR_ADD_DR_MODE, ret_ra, ot_menu, 0u, 0u, 0u);

    /* Cursor arrow in OT[42] (drawn on top of the panel and selection bar). */
    cpu->write_half(RAM_CURSOR_X, 172u);
    cpu->write_half(RAM_CURSOR_Y, (uint16_t)(220u + (uint16_t)cursor * 28u));
    (void)psx_mod_call_guest(cpu, ADDR_DRAW_ARROW, ret_ra, 0x1Eu, 0u, 0u, 0u);

    cpu->gpr[29] = saved_sp;
    cpu->write_word(RAM_OT_TEXT_SLOT, ot_hud);
    cpu->gpr[2] = 1u;
    return 1;
}

PSX_MOD_CONSTRUCTOR(tobal2_register_pause_menu) {
    if (func_override_add_guarded("tobal2.pause_menu", ADDR_PAUSE_FUNC,
                                  pause_menu_override, k_pause_guard, 4,
                                  120) == FO_OK) {
        func_override_install();
    }
}
