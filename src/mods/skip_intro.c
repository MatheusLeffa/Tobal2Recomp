/*
 * Tobal 2: "Skip intro" mod plugin (package tobal2.skip-intro).
 *
 * When enabled in the launcher, skips ONLY the initial boot sequence:
 *  - the opening SQUARESOFT banner load/upload (0x80055278) and its VSync
 *    fade-in/hold/fade-out script (0x800208B4 with $a0 == 0x800C4DA0);
 *  - state 1 Squaresoft banner wait tick (0x8001CB88);
 *  - the initial boot FMV pair \DFLOGO.STR;1 + \OPENING.STR;1 (0x8007BBBC).
 *
 * All other videos in the game (Quest cutscenes, Tournament character endings,
 * Options movies, and later Attract Mode loops once the Title Screen has been
 * reached) play normally — global auto_skip_fmv is never touched.
 */
#include "cpu_state.h"
#include "mod_plugins.h"

#include <stdint.h>

#define PLUGIN_ID "tobal2.skip-intro"

#define ADDR_SQUARESOFT_LOAD   0x80055278u
#define ADDR_SQUARESOFT_FADE   0x800208B4u
#define ADDR_INTRO_TICK        0x8001CB88u
#define ADDR_OPENING_MOVIES    0x8007BBBCu

#define RAM_SQUARESOFT_SCRIPT  0x800C4DA0u

/* Set to 1 on plugin activation at session start; cleared to 0 as soon as the
 * initial boot opening movies (0x8007BBBC) are skipped or the Title Screen has
 * initialized *(u32*)($gp + 48). */
static int g_boot_intro_pending = 0;

/* First 4 MIPS words of 0x80055278 in SLPM_860.33. */
static const uint32_t k_squaresoft_load_guard[4] = {
    0x27BDFFE8u, /* addiu $sp, $sp, -24 */
    0xAFBF0010u, /* sw    $ra, 16($sp) */
    0x0C029D4Au, /* jal   0x800A7528 */
    0x3404A000u, /* ori   $a0, $zero, 0xA000 */
};

/* First 4 MIPS words of 0x800208B4 in SLPM_860.33. */
static const uint32_t k_squaresoft_fade_guard[4] = {
    0xAF8401ACu, /* sw $a0, 428($gp) */
    0xAF8001B0u, /* sw $zero, 432($gp) */
    0x03E00008u, /* jr $ra */
    0x00000000u, /* nop */
};

/* First 4 MIPS words of 0x8001CB88 in SLPM_860.33. */
static const uint32_t k_intro_guard[4] = {
    0x27BDFFE8u, /* addiu $sp, $sp, -24 */
    0x9383109Cu, /* lbu   $v1, 4252($gp) */
    0x34020001u, /* ori   $v0, $zero, 1 */
    0x10620020u, /* beq   $v1, $v0, 0x8001CC18 */
};

/* First 4 MIPS words of 0x8007BBBC (\DFLOGO.STR;1 + \OPENING.STR;1). */
static const uint32_t k_opening_movies_guard[4] = {
    0x27BDFFE8u, /* addiu $sp, $sp, -24 */
    0xAFB00010u, /* sw    $s0, 16($sp) */
    0x3C10800Du, /* lui   $s0, 0x800D */
    0x26104814u, /* addiu $s0, $s0, 0x4814 */
};

static void skip_intro_reset(void) {
    g_boot_intro_pending = 0;
}

static void skip_intro_activate(void) {
    g_boot_intro_pending = 1;
}

static int is_initial_boot(CPUState* cpu) {
    if (!g_boot_intro_pending) return 0;
    /* Main state byte 4232($gp) is 0 -> 1 -> 0x21 during initial boot, then
     * transitions to >= 2 once the Title Screen is reached. */
    const uint32_t gp = cpu->gpr[28];
    if ((gp & 0xFF000000u) == 0x80000000u) {
        const uint8_t state = cpu->read_byte(gp + 4232u);
        if (state >= 2u && state != 0x21u) {
            g_boot_intro_pending = 0;
            return 0;
        }
    }
    return 1;
}

static int skip_squaresoft_load_override(CPUState* cpu) {
    if (!is_initial_boot(cpu)) return 0;
    return 1;
}

static int skip_squaresoft_fade_override(CPUState* cpu) {
    if (!is_initial_boot(cpu)) return 0;
    if (cpu->gpr[4] != RAM_SQUARESOFT_SCRIPT) return 0;
    return 1;
}

static int skip_intro_tick_override(CPUState* cpu) {
    if (!is_initial_boot(cpu)) return 0;
    /* Returning nonzero from 0x8001CB88 tells state 1 (0x80013CD8) that the
     * banner phase has finished, advancing immediately to 0x8007BBBC -> Title. */
    cpu->gpr[2] = 1u;
    return 1;
}

static int skip_opening_movies_override(CPUState* cpu) {
    if (!is_initial_boot(cpu)) return 0;
    g_boot_intro_pending = 0;
    cpu->gpr[2] = 0u;
    return 1;
}

PSX_MOD_CONSTRUCTOR(tobal2_register_skip_intro_plugin) {
    (void)psx_mod_register_session_reset_plugin(PLUGIN_ID, skip_intro_reset);
    (void)psx_mod_register_activation_plugin(PLUGIN_ID, skip_intro_activate);
    (void)psx_mod_register_function_override(
        PLUGIN_ID ":squaresoft_load", ADDR_SQUARESOFT_LOAD,
        skip_squaresoft_load_override, k_squaresoft_load_guard, 4, 16);
    (void)psx_mod_register_function_override(
        PLUGIN_ID ":squaresoft_fade", ADDR_SQUARESOFT_FADE,
        skip_squaresoft_fade_override, k_squaresoft_fade_guard, 4, 4);
    (void)psx_mod_register_function_override(
        PLUGIN_ID ":intro_tick", ADDR_INTRO_TICK, skip_intro_tick_override,
        k_intro_guard, 4, 16);
    (void)psx_mod_register_function_override(
        PLUGIN_ID ":opening_movies", ADDR_OPENING_MOVIES,
        skip_opening_movies_override, k_opening_movies_guard, 4, 16);
}
