/*
 * Tobal 2: Title Screen "EXIT" option (6th item after OPTIONS).
 *
 * Adds "EXIT" below OPTIONS in func_80053298 (0x80053298) and extends the
 * title menu controller 0x80015444 to wrap 0..5. Confirming "EXIT" pushes an
 * SDL quit event so the runtime shuts down cleanly and closes the game.
 *
 * Reads the dynamic X coordinates from 0x800532A8 / 0x800533A4 / 0x800533B8 /
 * 0x80053478 / 0x800534D8 / 0x80053500 so both Japanese (stock) and English
 * (mods/lang_extra/en.toml widened box) layouts stay centred and aligned.
 */
#include "cpu_state.h"
#include "func_override.h"
#include "mod_plugins.h"

#if defined(PSX_SDL3)
#include <SDL3/SDL.h>
#else
#include <SDL.h>
#endif

#include <stdint.h>
#include <string.h>

extern uint32_t psx_peek_word_untraced(uint32_t addr);

#define ADDR_TITLE_DRAW      0x80053298u
#define ADDR_TITLE_UPDATE    0x80015444u
#define ADDR_DRAW_TEXT_FG    0x80029758u
#define ADDR_DRAW_TEXT_SH    0x80022518u
#define ADDR_DRAW_HUD_TEXT   0x80029954u
#define ADDR_DRAW_ARROW      0x80021E60u
#define ADDR_ADD_PRIM        0x800AEE00u
#define ADDR_ADD_DR_MODE     0x80020244u
#define ADDR_PLAY_SFX        0x80062424u
#define ADDR_UNK_5A8D0       0x8005A8D0u

#define RAM_PRIM_PTR         0x800F8528u
#define RAM_TEXT_STYLE       0x800F85D8u
#define RAM_TEXT_SHADOW_COL  0x800F85DCu
#define RAM_COPY_STR         0x800F885Cu
#define RAM_CURSOR_X         0x800F9180u
#define RAM_CURSOR_Y         0x800F9188u
#define RAM_OT_BASE          0x800F9350u
#define RAM_OT_TEXT_SLOT     0x800F93B8u
#define RAM_SEL_FONT_PTR     0x800C5000u
#define RAM_NORM_FONT_PTR    0x800C4F50u
#define RAM_TITLE_PTR_TABLE  0x800C9CB8u
#define RAM_PAD1_TRIG        0x80128872u
#define RAM_PAD2_TRIG        0x8012888Au

#define PAD_UP               0x1000u
#define PAD_DOWN             0x4000u
#define PAD_CONFIRM_MASK     0x08F0u

/* First 4 words of 0x80053298 (untouched by mods/lang_extra/en.toml). */
static const uint32_t k_title_draw_guard[4] = {
    0x3C028010u, /* lui   $v0, 0x8010 */
    0x8C429350u, /* lw    $v0, -27824($v0) */
    0x27BDFFD0u, /* addiu $sp, $sp, -48 */
    0xAFB3001Cu, /* sw    $s3, 28($sp) */
};

/* First 4 words of 0x80015444. */
static const uint32_t k_title_update_guard[4] = {
    0x27BDFFE0u, /* addiu $sp, $sp, -32 */
    0x34030007u, /* ori   $v1, $zero, 7 */
    0x3C028010u, /* lui   $v0, 0x8010 */
    0x244201E4u, /* addiu $v0, $v0, 484 */
};

static void add_quad(CPUState* cpu, uint32_t ret_ra, uint32_t ot_slot,
                     int16_t x0, int16_t y0, int16_t x1, int16_t y1,
                     uint8_t r, uint8_t g, uint8_t b) {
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

static uint16_t read_imm16(uint32_t addr, uint16_t fallback) {
    const uint32_t w = psx_peek_word_untraced(addr);
    if ((w >> 26) != 0x0Du) return fallback; /* ori */
    return (uint16_t)(w & 0xFFFFu);
}

static int title_draw_override(CPUState* cpu) {
    const uint32_t gp = cpu->gpr[28];
    const uint32_t ret_ra = cpu->gpr[31];

    const uint16_t text_x = read_imm16(0x800532A8u, 200u);
    const uint16_t bar_x0 = read_imm16(0x800533A4u, 166u);
    const uint16_t bar_x1 = read_imm16(0x800533B8u, 346u);
    const uint16_t arrow_x = read_imm16(0x80053478u, 168u);
    const uint16_t box_x0 = read_imm16(0x800534D8u, 152u);
    const uint16_t box_x1 = read_imm16(0x80053500u, 360u);

    const uint32_t cursor = cpu->read_word(gp + 52u);
    const uint32_t ot_base = cpu->read_word(RAM_OT_BASE);
    const uint32_t ot_slot = ot_base + 160u;
    cpu->write_word(RAM_OT_TEXT_SLOT, ot_slot);

    const int16_t y_base = 292;
    const int16_t y_step = 20;

    const uint32_t saved_sp = cpu->gpr[29];
    const uint32_t str_exit = (saved_sp - 16u) & ~3u;
    cpu->write_byte(str_exit + 0u, 'E');
    cpu->write_byte(str_exit + 1u, 'X');
    cpu->write_byte(str_exit + 2u, 'I');
    cpu->write_byte(str_exit + 3u, 'T');
    cpu->write_byte(str_exit + 4u, 0u);
    cpu->gpr[29] = str_exit;

    /* 1. Draw all 6 menu items (foreground + drop shadow) using the native
     * Title Screen font renderer (0x80029758 + 0x80022518), which maps plain
     * ASCII 'A'..'Z' directly to the resident fullwidth menu font sheet in
     * both Japanese (same font used by "VS") and English modes. */
    for (uint32_t i = 0; i < 6u; ++i) {
        cpu->write_half(RAM_CURSOR_X, text_x);
        cpu->write_half(RAM_CURSOR_Y, (uint16_t)(y_base + (int16_t)(i * y_step)));
        cpu->write_word(RAM_TEXT_STYLE,
                        (i == cursor) ? RAM_SEL_FONT_PTR : RAM_NORM_FONT_PTR);
        const uint32_t str_ptr =
            (i < 5u) ? cpu->read_word(RAM_TITLE_PTR_TABLE + i * 4u) : str_exit;
        (void)psx_mod_call_guest(cpu, ADDR_DRAW_TEXT_FG, ret_ra, str_ptr, 0u, 0u, 0u);
    }

    cpu->write_word(RAM_TEXT_STYLE, RAM_NORM_FONT_PTR);
    cpu->write_word(RAM_TEXT_SHADOW_COL, 0x00202020u);
    for (uint32_t i = 0; i < 6u; ++i) {
        cpu->write_half(RAM_CURSOR_X, (uint16_t)(text_x + 2u));
        cpu->write_half(RAM_CURSOR_Y, (uint16_t)(y_base + 2 + (int16_t)(i * y_step)));
        const uint32_t str_ptr =
            (i < 5u) ? cpu->read_word(RAM_TITLE_PTR_TABLE + i * 4u) : str_exit;
        (void)psx_mod_call_guest(cpu, ADDR_DRAW_TEXT_SH, ret_ra, str_ptr, 0u, 0u, 0u);
    }
    cpu->gpr[29] = saved_sp;

    /* 3. Selection bar. */
    const int16_t bar_y0 = (int16_t)(y_base - 2 + (int16_t)cursor * y_step);
    add_quad(cpu, ret_ra, ot_slot, (int16_t)bar_x0, bar_y0, (int16_t)bar_x1,
             (int16_t)(bar_y0 + y_step), 0x10u, 0x10u, 0x10u);

    /* 4. Arrow sprite. */
    cpu->write_half(RAM_CURSOR_X, arrow_x);
    cpu->write_half(RAM_CURSOR_Y, (uint16_t)(y_base + (int16_t)cursor * y_step));
    (void)psx_mod_call_guest(cpu, ADDR_DRAW_ARROW, ret_ra, 0x1Eu, 0u, 0u, 0u);

    /* 5. Smoked-glass background panel + DR_MODE. */
    add_quad(cpu, ret_ra, ot_slot, (int16_t)box_x0, 284, (int16_t)box_x1, 414,
             0x10u, 0x10u, 0x10u);
    (void)psx_mod_call_guest(cpu, ADDR_ADD_DR_MODE, ret_ra, ot_slot, 0u, 0u, 0u);

    /* 6. Copyright footer (identical to 0x8005358C..0x800535F4). */
    const uint32_t r0 =
        psx_mod_call_guest(cpu, ADDR_UNK_5A8D0, ret_ra, ot_slot, 0u, 0x68u, 0x1A4u);
    const int16_t w0 = (int16_t)cpu->read_half(r0 + 16u);
    (void)psx_mod_call_guest(cpu, ADDR_DRAW_HUD_TEXT, ret_ra, RAM_COPY_STR,
                             (uint32_t)(w0 + 104), 0x1A8u, 0u);
    const uint32_t r1 =
        psx_mod_call_guest(cpu, ADDR_UNK_5A8D0, ret_ra, ot_slot, 1u,
                             (uint32_t)(w0 + 264), 0x1A4u);
    const int16_t w1 = (int16_t)cpu->read_half(r1 + 16u);
    (void)psx_mod_call_guest(cpu, ADDR_UNK_5A8D0, ret_ra, ot_slot, 2u,
                             (uint32_t)(w0 + 136 + w1 - 5), 0x1A4u);

    return 1;
}

static void clear_pad_bits(CPUState* cpu, uint16_t mask) {
    const uint16_t p1 = cpu->read_half(RAM_PAD1_TRIG);
    const uint16_t p2 = cpu->read_half(RAM_PAD2_TRIG);
    cpu->write_half(RAM_PAD1_TRIG, (uint16_t)(p1 & ~mask));
    cpu->write_half(RAM_PAD2_TRIG, (uint16_t)(p2 & ~mask));
}

static int title_update_override(CPUState* cpu) {
    const uint32_t gp = cpu->gpr[28];
    const uint32_t ret_ra = cpu->gpr[31];
    uint16_t pressed =
        cpu->read_half(RAM_PAD1_TRIG) | cpu->read_half(RAM_PAD2_TRIG);
    uint32_t cursor = cpu->read_word(gp + 52u);

    if (cursor == 5u && (pressed & PAD_CONFIRM_MASK) != 0u) {
        clear_pad_bits(cpu, PAD_CONFIRM_MASK);
        (void)psx_mod_call_guest(cpu, ADDR_PLAY_SFX, ret_ra, 0u, 0x9Du, 0u, 0u);
        SDL_Event ev;
        memset(&ev, 0, sizeof(ev));
#if defined(PSX_SDL3)
        ev.type = SDL_EVENT_QUIT;
#else
        ev.type = SDL_QUIT;
#endif
        SDL_PushEvent(&ev);
        return 1;
    }

    int handled_nav = 0;
    uint32_t next_cursor = cursor;
    if (cursor == 5u) {
        if (pressed & PAD_UP) {
            next_cursor = 4u;
            clear_pad_bits(cpu, PAD_UP);
            handled_nav = 1;
        } else if (pressed & PAD_DOWN) {
            next_cursor = 0u;
            clear_pad_bits(cpu, PAD_DOWN);
            handled_nav = 1;
        }
    } else if (cursor == 4u && (pressed & PAD_DOWN) != 0u) {
        next_cursor = 5u;
        clear_pad_bits(cpu, PAD_DOWN);
        handled_nav = 1;
    } else if (cursor == 0u && (pressed & PAD_UP) != 0u) {
        next_cursor = 5u;
        clear_pad_bits(cpu, PAD_UP);
        handled_nav = 1;
    }

    if (handled_nav) {
        cpu->write_word(gp + 52u, next_cursor);
        (void)psx_mod_call_guest(cpu, ADDR_PLAY_SFX, ret_ra, 0u, 0x9Cu, 0u, 0u);
    }

    func_override_call_original(cpu);
    return 1;
}

PSX_MOD_CONSTRUCTOR(tobal2_register_title_exit) {
    int added = 0;
    if (func_override_add_guarded("tobal2.title_draw", ADDR_TITLE_DRAW,
                                  title_draw_override, k_title_draw_guard, 4,
                                  FO_CREDIT_SELF) == FO_OK) {
        added = 1;
    }
    if (func_override_add_guarded("tobal2.title_update", ADDR_TITLE_UPDATE,
                                  title_update_override, k_title_update_guard, 4,
                                  FO_CREDIT_SELF) == FO_OK) {
        added = 1;
    }
    if (added) func_override_install();
}
