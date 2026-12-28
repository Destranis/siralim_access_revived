// quest_targets.h: which world objects are the target of which quest.
//
// The game draws no quest markers, but the interaction event (KeyPress_69) of each quest object, or
// bc_HandleBattleAftermath for objects that start a fight, progresses a constant quest id. The table
// below lists those pairs, read from SiralimUltimate.exe and checked against the quest descriptions.
// Things a quest object asks for (wood for a tent, a key for a chest) count as targets too.
//
// Pure logic without game calls, so tests.cpp can include it.

#pragma once
#include <string.h>

// Extra condition an instance must meet before it counts as a target.
enum QuestTargetNeed {
    QT_ANY = 0,
    QT_CURSED,      // obj_treasurechest: only the cursed chest
    QT_GUARDIAN,    // obj_enemy: Nether Guardians
    QT_NEMESIS,     // obj_enemy: Nemesis creatures
    QT_INVADER,     // obj_enemy: spawned by a Cursed Phylactery or a haunted chest
    QT_STORY_BOSS,  // obj_boss: told apart by its battle type (btype), see QuestBossType
    QT_PORTAL_BOSS,
    QT_NETHER_BOSS,
    QT_FALSE_GOD,
    QT_UNLIT,       // obj_miscfire: a lit fire only changes its sprite
    QT_VALVE_OFF    // obj_reactor_valve: an open valve may stay without setting "used"
};

// Quest ids start at 0 (Natural Born Killer), so "no quest" needs its own value.
#define QUEST_NONE (-1)

// Sprite of an obj_miscfire that is already lit (KeyPress_69 swaps 10689 for it).
#define SPRITE_MISCFIRE_LIT 10688

// btype that scr_Portal or obj_controller gives an obj_boss, or 0 when the condition is not about a boss.
static inline int QuestBossType(QuestTargetNeed need) {
    switch (need) {
        case QT_STORY_BOSS:  return 36;
        case QT_PORTAL_BOSS: return 16;
        case QT_NETHER_BOSS: return 38;
        case QT_FALSE_GOD:   return 88;
        default:             return 0;
    }
}

struct QuestTargetDef {
    const char* objName;
    int questId;
    QuestTargetNeed need;
    int objIndex;           // filled at runtime during PROBE_EXPLORE
};

static QuestTargetDef g_questTargetDefs[] = {
    { "obj_alchemy", 26, QT_ANY, -1 },
    { "obj_amalg_bluerunestone", 522, QT_ANY, -1 },
    { "obj_amalg_brazier", 517, QT_ANY, -1 },
    { "obj_amalg_chimeranest", 520, QT_ANY, -1 },
    { "obj_amalg_neonroses", 518, QT_ANY, -1 },
    { "obj_amalg_portal", 519, QT_ANY, -1 },
    { "obj_amalg_redrunestone", 521, QT_ANY, -1 },
    { "obj_angelshrine", 465, QT_ANY, -1 },
    { "obj_arcaneorb", 79, QT_ANY, -1 },
    { "obj_autumn_beartrap", 332, QT_ANY, -1 },
    { "obj_autumn_cove", 333, QT_ANY, -1 },
    { "obj_autumn_firewood", 334, QT_ANY, -1 },
    { "obj_autumn_flute", 336, QT_ANY, -1 },
    { "obj_autumn_squash1", 337, QT_ANY, -1 },
    { "obj_autumn_squash2", 337, QT_ANY, -1 },
    { "obj_autumn_squash3", 337, QT_ANY, -1 },
    { "obj_autumn_tent", 334, QT_ANY, -1 },
    { "obj_berrybush", 34, QT_ANY, -1 },
    { "obj_bigcandle", 10, QT_ANY, -1 },
    { "obj_blood_charredbones", 339, QT_ANY, -1 },
    { "obj_blood_chest", 342, QT_ANY, -1 },
    { "obj_blood_effigy", 338, QT_ANY, -1 },
    { "obj_blood_geyser", 340, QT_ANY, -1 },
    { "obj_blood_key", 342, QT_ANY, -1 },
    { "obj_blood_well", 343, QT_ANY, -1 },
    { "obj_bloodstain", 40, QT_ANY, -1 },
    { "obj_bookshelf_haunted", 111, QT_ANY, -1 },
    { "obj_bookshelf_sorcery", 21, QT_ANY, -1 },
    { "obj_bookshelf_sorcery", 302, QT_ANY, -1 },
    { "obj_boss", 41, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 71, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 87, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 104, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 311, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 315, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 333, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 360, QT_STORY_BOSS, -1 },
    { "obj_boss", 365, QT_STORY_BOSS, -1 },
    { "obj_boss", 371, QT_STORY_BOSS, -1 },
    { "obj_boss", 377, QT_STORY_BOSS, -1 },
    { "obj_boss", 381, QT_STORY_BOSS, -1 },
    { "obj_boss", 385, QT_STORY_BOSS, -1 },
    { "obj_boss", 389, QT_STORY_BOSS, -1 },
    { "obj_boss", 393, QT_STORY_BOSS, -1 },
    { "obj_boss", 397, QT_STORY_BOSS, -1 },
    { "obj_boss", 401, QT_STORY_BOSS, -1 },
    { "obj_boss", 405, QT_STORY_BOSS, -1 },
    { "obj_boss", 409, QT_STORY_BOSS, -1 },
    { "obj_boss", 413, QT_STORY_BOSS, -1 },
    { "obj_boss", 417, QT_STORY_BOSS, -1 },
    { "obj_boss", 421, QT_STORY_BOSS, -1 },
    { "obj_boss", 425, QT_STORY_BOSS, -1 },
    { "obj_boss", 429, QT_STORY_BOSS, -1 },
    { "obj_boss", 434, QT_STORY_BOSS, -1 },
    { "obj_boss", 438, QT_STORY_BOSS, -1 },
    { "obj_boss", 442, QT_STORY_BOSS, -1 },
    { "obj_boss", 445, QT_STORY_BOSS, -1 },
    { "obj_boss", 450, QT_NETHER_BOSS, -1 },
    { "obj_boss", 451, QT_FALSE_GOD, -1 },
    { "obj_boss", 459, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 496, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 509, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 519, QT_PORTAL_BOSS, -1 },
    { "obj_boss", 527, QT_PORTAL_BOSS, -1 },
    { "obj_breakable", 18, QT_ANY, -1 },
    { "obj_buildingmaterials", 6, QT_ANY, -1 },
    { "obj_cage", 49, QT_ANY, -1 },
    { "obj_cairn_jungle", 468, QT_ANY, -1 },
    { "obj_campfire", 27, QT_ANY, -1 },
    { "obj_chaos_livingember", 447, QT_ANY, -1 },
    { "obj_chaos_minivolcano", 448, QT_ANY, -1 },
    { "obj_colormushrooms", 89, QT_ANY, -1 },
    { "obj_combatant_knight", 110, QT_ANY, -1 },
    { "obj_conch_island", 94, QT_ANY, -1 },
    { "obj_conch_underwater", 72, QT_ANY, -1 },
    { "obj_corpseshrine", 289, QT_ANY, -1 },
    { "obj_crab", 297, QT_ANY, -1 },
    { "obj_dam_antiqueclock", 497, QT_ANY, -1 },
    { "obj_dam_battery", 495, QT_ANY, -1 },
    { "obj_dam_clockworkgears", 493, QT_ANY, -1 },
    { "obj_dam_generator", 495, QT_ANY, -1 },
    { "obj_dam_portal", 496, QT_ANY, -1 },
    { "obj_dam_scrap", 494, QT_ANY, -1 },
    { "obj_dam_shinygear", 498, QT_ANY, -1 },
    { "obj_deathflower", 56, QT_ANY, -1 },
    { "obj_decorarms", 471, QT_ANY, -1 },
    { "obj_depths_bluestone", 483, QT_ANY, -1 },
    { "obj_depths_glowingpit", 484, QT_ANY, -1 },
    { "obj_depths_hive", 486, QT_ANY, -1 },
    { "obj_depths_musicalcrystals", 481, QT_ANY, -1 },
    { "obj_depths_redstone", 482, QT_ANY, -1 },
    { "obj_depths_wormpit", 485, QT_ANY, -1 },
    { "obj_devilsnest", 64, QT_ANY, -1 },
    { "obj_dragonegg", 296, QT_ANY, -1 },
    { "obj_driftwood", 103, QT_ANY, -1 },
    { "obj_dubloon", 75, QT_ANY, -1 },
    { "obj_dutycitizen", 5, QT_ANY, -1 },
    { "obj_dutyknight", 4, QT_ANY, -1 },
    { "obj_dutynpc", 19, QT_ANY, -1 },
    { "obj_dutyrunawaycrit", 13, QT_ANY, -1 },
    { "obj_effigy", 466, QT_ANY, -1 },
    { "obj_enemy", 0, QT_ANY, -1 },
    { "obj_enemy", 16, QT_GUARDIAN, -1 },
    { "obj_enemy", 17, QT_ANY, -1 },
    { "obj_enemy", 281, QT_NEMESIS, -1 },
    { "obj_enemy", 286, QT_INVADER, -1 },
    { "obj_enemy", 287, QT_INVADER, -1 },
    { "obj_enemy", 289, QT_ANY, -1 },
    { "obj_erebyss_lightskull", 462, QT_ANY, -1 },
    { "obj_fae_cache", 532, QT_ANY, -1 },
    { "obj_fae_chasefairy", 533, QT_ANY, -1 },
    { "obj_fae_dreamcatcher", 530, QT_ANY, -1 },
    { "obj_fae_fountain", 529, QT_ANY, -1 },
    { "obj_fae_mischieffairy", 531, QT_ANY, -1 },
    { "obj_fae_orbs", 534, QT_ANY, -1 },
    { "obj_falsegodportal", 451, QT_ANY, -1 },
    { "obj_falsegodrune", 451, QT_ANY, -1 },
    { "obj_firewood_snow", 29, QT_ANY, -1 },
    { "obj_floortrap_grassland", 46, QT_ANY, -1 },
    { "obj_flowers_desert", 102, QT_ANY, -1 },
    { "obj_flytrap", 38, QT_ANY, -1 },
    { "obj_friden_relic", 452, QT_ANY, -1 },
    { "obj_fridenkey", 78, QT_ANY, -1 },
    { "obj_frozenyeti", 293, QT_ANY, -1 },
    { "obj_fruit_orange", 91, QT_ANY, -1 },
    { "obj_fruit_pink", 91, QT_ANY, -1 },
    { "obj_fruit_yellow", 91, QT_ANY, -1 },
    { "obj_fruitoflife", 66, QT_ANY, -1 },
    { "obj_gallery_animation", 524, QT_ANY, -1 },
    { "obj_gallery_key", 528, QT_ANY, -1 },
    { "obj_gallery_largechest", 528, QT_ANY, -1 },
    { "obj_gallery_masochist", 523, QT_ANY, -1 },
    { "obj_gallery_paintbrush", 526, QT_ANY, -1 },
    { "obj_gallery_portal", 527, QT_ANY, -1 },
    { "obj_gallery_sculpture", 525, QT_ANY, -1 },
    { "obj_gem_chestlarge", 312, QT_ANY, -1 },
    { "obj_gem_cruncherdust", 319, QT_ANY, -1 },
    { "obj_gem_dust", 318, QT_ANY, -1 },
    { "obj_gem_giantgem", 317, QT_ANY, -1 },
    { "obj_gem_horseshoe", 316, QT_ANY, -1 },
    { "obj_gem_key", 312, QT_ANY, -1 },
    { "obj_gem_portal", 315, QT_ANY, -1 },
    { "obj_gem_rainbowwell_small", 313, QT_ANY, -1 },
    { "obj_gempile", 48, QT_ANY, -1 },
    { "obj_godaltar", 359, QT_ANY, -1 },
    { "obj_godaltar", 364, QT_ANY, -1 },
    { "obj_godaltar", 370, QT_ANY, -1 },
    { "obj_godaltar", 376, QT_ANY, -1 },
    { "obj_godaltar", 380, QT_ANY, -1 },
    { "obj_godaltar", 384, QT_ANY, -1 },
    { "obj_godaltar", 388, QT_ANY, -1 },
    { "obj_godaltar", 392, QT_ANY, -1 },
    { "obj_godaltar", 396, QT_ANY, -1 },
    { "obj_godaltar", 400, QT_ANY, -1 },
    { "obj_godaltar", 404, QT_ANY, -1 },
    { "obj_godaltar", 408, QT_ANY, -1 },
    { "obj_godaltar", 412, QT_ANY, -1 },
    { "obj_godaltar", 416, QT_ANY, -1 },
    { "obj_godaltar", 420, QT_ANY, -1 },
    { "obj_godaltar", 424, QT_ANY, -1 },
    { "obj_godaltar", 428, QT_ANY, -1 },
    { "obj_godaltar", 432, QT_ANY, -1 },
    { "obj_godaltar", 433, QT_ANY, -1 },
    { "obj_godaltar", 437, QT_ANY, -1 },
    { "obj_godaltar", 441, QT_ANY, -1 },
    { "obj_godaltar", 449, QT_ANY, -1 },
    { "obj_godaltar", 472, QT_ANY, -1 },
    { "obj_godaltar", 473, QT_ANY, -1 },
    { "obj_godaltar", 474, QT_ANY, -1 },
    { "obj_godaltar", 475, QT_ANY, -1 },
    { "obj_godaltar", 476, QT_ANY, -1 },
    { "obj_godaltar", 477, QT_ANY, -1 },
    { "obj_godaltar", 478, QT_ANY, -1 },
    { "obj_godaltar", 479, QT_ANY, -1 },
    { "obj_godaltar", 480, QT_ANY, -1 },
    { "obj_goldcoins", 1, QT_ANY, -1 },
    { "obj_goldfeather", 44, QT_ANY, -1 },
    { "obj_gonfurian_supplies", 453, QT_ANY, -1 },
    { "obj_grassland_pinwheel", 291, QT_ANY, -1 },
    { "obj_grassland_water", 46, QT_ANY, -1 },
    { "obj_grasslandflowers", 290, QT_ANY, -1 },
    { "obj_hauntedchest", 287, QT_ANY, -1 },
    { "obj_hive_deck", 507, QT_ANY, -1 },
    { "obj_hive_dwarf", 506, QT_ANY, -1 },
    { "obj_hive_houseofcards", 510, QT_ANY, -1 },
    { "obj_hive_largeslot", 505, QT_ANY, -1 },
    { "obj_hive_portal", 509, QT_ANY, -1 },
    { "obj_hive_smallslot", 508, QT_ANY, -1 },
    { "obj_hunterslodge", 298, QT_ANY, -1 },
    { "obj_hut_island", 94, QT_ANY, -1 },
    { "obj_hut_jungle", 89, QT_ANY, -1 },
    { "obj_hyacinth", 37, QT_ANY, -1 },
    { "obj_icediamond", 32, QT_ANY, -1 },
    { "obj_igloo", 29, QT_ANY, -1 },
    { "obj_imcave", 299, QT_ANY, -1 },
    { "obj_inscription", 9, QT_ANY, -1 },
    { "obj_ironmaiden", 51, QT_ANY, -1 },
    { "obj_jellyfish", 295, QT_ANY, -1 },
    { "obj_juju", 99, QT_ANY, -1 },
    { "obj_lab_automaton", 490, QT_ANY, -1 },
    { "obj_lab_modron", 487, QT_ANY, -1 },
    { "obj_lab_robopart", 491, QT_ANY, -1 },
    { "obj_lab_schematic", 492, QT_ANY, -1 },
    { "obj_lab_shinycog", 488, QT_ANY, -1 },
    { "obj_lab_weaponpile", 489, QT_ANY, -1 },
    { "obj_land_book", 503, QT_ANY, -1 },
    { "obj_land_bookshelf", 503, QT_ANY, -1 },
    { "obj_land_card1", 502, QT_ANY, -1 },
    { "obj_land_card2", 502, QT_ANY, -1 },
    { "obj_land_card3", 502, QT_ANY, -1 },
    { "obj_land_horsefigurine", 504, QT_ANY, -1 },
    { "obj_land_robes", 499, QT_ANY, -1 },
    { "obj_land_scale_left", 500, QT_ANY, -1 },
    { "obj_land_scale_right", 501, QT_ANY, -1 },
    { "obj_largechest", 78, QT_ANY, -1 },
    { "obj_lister_starfish", 458, QT_ANY, -1 },
    { "obj_log_grassland", 47, QT_ANY, -1 },
    { "obj_lostspirit", 288, QT_ANY, -1 },
    { "obj_mask", 77, QT_ANY, -1 },
    { "obj_meteor", 86, QT_ANY, -1 },
    { "obj_mirrorball", 70, QT_ANY, -1 },
    { "obj_miscfire", 11, QT_UNLIT, -1 },
    { "obj_moonorb", 79, QT_ANY, -1 },
    { "obj_mushroom_nature", 35, QT_ANY, -1 },
    { "obj_mushrooms_death", 54, QT_ANY, -1 },
    { "obj_mushrooms_nature", 36, QT_ANY, -1 },
    { "obj_netherbossportal", 450, QT_ANY, -1 },
    { "obj_netherorbow", 8, QT_ANY, -1 },
    { "obj_nomads", 47, QT_ANY, -1 },
    { "obj_oasis", 101, QT_ANY, -1 },
    { "obj_obelisklife", 67, QT_ANY, -1 },
    { "obj_obelisknature", 42, QT_ANY, -1 },
    { "obj_orangemushrooms", 89, QT_ANY, -1 },
    { "obj_pandtoken", 61, QT_ANY, -1 },
    { "obj_paper", 52, QT_ANY, -1 },
    { "obj_pelt", 3, QT_ANY, -1 },
    { "obj_pineapple", 97, QT_ANY, -1 },
    { "obj_pinkmushrooms", 89, QT_ANY, -1 },
    { "obj_plasmaportal", 71, QT_ANY, -1 },
    { "obj_poisonflower", 39, QT_ANY, -1 },
    { "obj_potion", 22, QT_ANY, -1 },
    { "obj_potionshelf_haunted", 112, QT_ANY, -1 },
    { "obj_purgatory_brain", 320, QT_ANY, -1 },
    { "obj_purgatory_mirror", 323, QT_ANY, -1 },
    { "obj_purgatory_obelisk_darkness", 324, QT_ANY, -1 },
    { "obj_purgatory_statue3", 325, QT_ANY, -1 },
    { "obj_purgatory_tithe", 321, QT_ANY, -1 },
    { "obj_quicksand", 104, QT_ANY, -1 },
    { "obj_reactor_babyslime", 327, QT_ANY, -1 },
    { "obj_reactor_cache", 329, QT_ANY, -1 },
    { "obj_reactor_paper", 331, QT_ANY, -1 },
    { "obj_reactor_potion", 330, QT_ANY, -1 },
    { "obj_reactor_valve", 326, QT_VALVE_OFF, -1 },
    { "obj_regalis_ichor", 454, QT_ANY, -1 },
    { "obj_regalis_scroll", 455, QT_ANY, -1 },
    { "obj_regalis_spidershrine", 463, QT_ANY, -1 },
    { "obj_relic", 100, QT_ANY, -1 },
    { "obj_renegademage", 282, QT_ANY, -1 },
    { "obj_resource", 33, QT_ANY, -1 },
    { "obj_resource", 53, QT_ANY, -1 },
    { "obj_resource", 60, QT_ANY, -1 },
    { "obj_resource", 69, QT_ANY, -1 },
    { "obj_resource", 90, QT_ANY, -1 },
    { "obj_resource", 95, QT_ANY, -1 },
    { "obj_resource", 108, QT_ANY, -1 },
    { "obj_resource", 306, QT_ANY, -1 },
    { "obj_resource", 322, QT_ANY, -1 },
    { "obj_resource", 328, QT_ANY, -1 },
    { "obj_resource", 335, QT_ANY, -1 },
    { "obj_resource", 341, QT_ANY, -1 },
    { "obj_riddledwarf", 284, QT_ANY, -1 },
    { "obj_rift", 87, QT_ANY, -1 },
    { "obj_robes", 2, QT_ANY, -1 },
    { "obj_rock_chaos", 62, QT_ANY, -1 },
    { "obj_rock_death", 464, QT_ANY, -1 },
    { "obj_scroll_dungeon", 467, QT_ANY, -1 },
    { "obj_shadowcage", 305, QT_ANY, -1 },
    { "obj_shell_underwater", 73, QT_ANY, -1 },
    { "obj_shipwreck_island", 98, QT_ANY, -1 },
    { "obj_shipwreck_underwater", 76, QT_ANY, -1 },
    { "obj_shipwrecksmall_underwater", 76, QT_ANY, -1 },
    { "obj_shrine", 286, QT_ANY, -1 },
    { "obj_siralimmage", 283, QT_ANY, -1 },
    { "obj_skull_chaos", 58, QT_ANY, -1 },
    { "obj_skullpile", 57, QT_ANY, -1 },
    { "obj_snowtomb", 30, QT_ANY, -1 },
    { "obj_sorcery_portal", 303, QT_ANY, -1 },
    { "obj_sorcery_splat", 285, QT_ANY, -1 },
    { "obj_space_spire", 301, QT_ANY, -1 },
    { "obj_spellgemfragment", 25, QT_ANY, -1 },
    { "obj_spidereggs", 107, QT_ANY, -1 },
    { "obj_spiderling", 105, QT_ANY, -1 },
    { "obj_spiritshrine", 288, QT_ANY, -1 },
    { "obj_starpiece", 65, QT_ANY, -1 },
    { "obj_starpiece", 300, QT_ANY, -1 },
    { "obj_sunflower", 290, QT_ANY, -1 },
    { "obj_sunorb", 79, QT_ANY, -1 },
    { "obj_telescope", 23, QT_ANY, -1 },
    { "obj_temple", 41, QT_ANY, -1 },
    { "obj_temple_bloodstainedaltar", 513, QT_ANY, -1 },
    { "obj_temple_bookshelf", 514, QT_ANY, -1 },
    { "obj_temple_livingvines", 516, QT_ANY, -1 },
    { "obj_temple_monolith", 511, QT_ANY, -1 },
    { "obj_temple_orb", 512, QT_ANY, -1 },
    { "obj_temple_statue", 515, QT_ANY, -1 },
    { "obj_tent_desert", 103, QT_ANY, -1 },
    { "obj_tombstone", 55, QT_ANY, -1 },
    { "obj_torture", 50, QT_ANY, -1 },
    { "obj_totem", 93, QT_ANY, -1 },
    { "obj_totemcorrupted", 45, QT_ANY, -1 },
    { "obj_treasurechest", 20, QT_CURSED, -1 },
    { "obj_treasuremap", 12, QT_ANY, -1 },
    { "obj_treasurepile", 43, QT_ANY, -1 },
    { "obj_treasurespot", 12, QT_ANY, -1 },
    { "obj_treefruit_orange", 469, QT_ANY, -1 },
    { "obj_treefruit_pink", 469, QT_ANY, -1 },
    { "obj_treefruit_yellow", 469, QT_ANY, -1 },
    { "obj_twinkle", 14, QT_ANY, -1 },
    { "obj_venedon_sewer", 459, QT_ANY, -1 },
    { "obj_victim", 106, QT_ANY, -1 },
    { "obj_void_cache", 310, QT_ANY, -1 },
    { "obj_void_geyser", 307, QT_ANY, -1 },
    { "obj_void_portal", 311, QT_ANY, -1 },
    { "obj_void_relic", 309, QT_ANY, -1 },
    { "obj_void_rift_h", 304, QT_ANY, -1 },
    { "obj_void_rift_v", 304, QT_ANY, -1 },
    { "obj_void_shadowlocker", 305, QT_ANY, -1 },
    { "obj_void_wisps", 308, QT_ANY, -1 },
    { "obj_vulcanar_magmaorb", 460, QT_ANY, -1 },
    { "obj_vulcanar_shrine", 461, QT_ANY, -1 },
    { "obj_weaponsarmor", 7, QT_ANY, -1 },
    { "obj_wightgrave", 294, QT_ANY, -1 },
    { "obj_winter_flag", 292, QT_ANY, -1 },
    { "obj_yseros_shrine", 456, QT_ANY, -1 },
    { "obj_yseros_treasure", 457, QT_ANY, -1 },
};
static const int NUM_QUEST_TARGET_DEFS = (int)(sizeof(g_questTargetDefs) / sizeof(g_questTargetDefs[0]));

// Objects the scanner lists only while a quest needs them. The minimap does the same for the plants
// and shells (scr_MiniMapObjectBanned); without the quest they are scenery.
struct QuestOnlyObjDef {
    const char* objName;
    const char* displayName;
    int objIndex;           // filled at runtime during PROBE_EXPLORE
};

static QuestOnlyObjDef g_questOnlyObjDefs[] = {
    { "obj_berrybush", "Berry Bush", -1 },
    { "obj_conch_underwater", "Conch", -1 },
    { "obj_enemy", "Enemy", -1 },
    { "obj_floortrap_grassland", "Water", -1 },
    { "obj_flowers_desert", "Desert Flowers", -1 },
    { "obj_flytrap", "Flytrap", -1 },
    { "obj_hyacinth", "Hyacinth", -1 },
    { "obj_mushroom_nature", "Large Mushroom", -1 },
    { "obj_shell_underwater", "Spiral Shell", -1 },
    { "obj_shipwreck_island", "Shipwreck", -1 },
    { "obj_skull_chaos", "Skull", -1 },
    { "obj_sunflower", "Sunflower", -1 },
};
static const int NUM_QUEST_ONLY_OBJ_DEFS = (int)(sizeof(g_questOnlyObjDefs) / sizeof(g_questOnlyObjDefs[0]));

// Castle quests point at a decoration (obj_decoration.did). Quests that continue in a realm (god
// altars, bosses) start at the Teleportation Shrine.
#define QUEST_DID_EVERETT    122    // only the instance with param2 == 0
#define QUEST_DID_BLACKSMITH 261
#define QUEST_DID_ENCHANTER  262
#define QUEST_DID_TELESHRINE 273
#define QUEST_DID_MENAGERIE  274
#define QUEST_DID_BRAZIER    392

struct QuestDecorationDef {
    int did;
    int questId;
};

static const QuestDecorationDef g_questDecorationDefs[] = {
    { QUEST_DID_EVERETT, 344 }, { QUEST_DID_EVERETT, 346 }, { QUEST_DID_EVERETT, 348 }, { QUEST_DID_EVERETT, 357 },
    { QUEST_DID_EVERETT, 361 }, { QUEST_DID_EVERETT, 362 }, { QUEST_DID_EVERETT, 366 }, { QUEST_DID_EVERETT, 367 },
    { QUEST_DID_EVERETT, 368 }, { QUEST_DID_EVERETT, 372 }, { QUEST_DID_EVERETT, 374 }, { QUEST_DID_EVERETT, 378 },
    { QUEST_DID_EVERETT, 382 }, { QUEST_DID_EVERETT, 386 }, { QUEST_DID_EVERETT, 390 }, { QUEST_DID_EVERETT, 394 },
    { QUEST_DID_EVERETT, 398 }, { QUEST_DID_EVERETT, 402 }, { QUEST_DID_EVERETT, 406 }, { QUEST_DID_EVERETT, 410 },
    { QUEST_DID_EVERETT, 414 }, { QUEST_DID_EVERETT, 418 }, { QUEST_DID_EVERETT, 422 }, { QUEST_DID_EVERETT, 426 },
    { QUEST_DID_EVERETT, 430 }, { QUEST_DID_EVERETT, 435 }, { QUEST_DID_EVERETT, 439 }, { QUEST_DID_EVERETT, 443 },
    { QUEST_DID_EVERETT, 446 }, { QUEST_DID_BLACKSMITH, 349 }, { QUEST_DID_BLACKSMITH, 350 }, { QUEST_DID_BLACKSMITH, 351 },
    { QUEST_DID_BLACKSMITH, 352 }, { QUEST_DID_ENCHANTER, 354 }, { QUEST_DID_ENCHANTER, 355 }, { QUEST_DID_MENAGERIE, 347 },
    { QUEST_DID_BRAZIER, 345 }, { QUEST_DID_TELESHRINE, 358 }, { QUEST_DID_TELESHRINE, 359 }, { QUEST_DID_TELESHRINE, 360 },
    { QUEST_DID_TELESHRINE, 363 }, { QUEST_DID_TELESHRINE, 364 }, { QUEST_DID_TELESHRINE, 365 }, { QUEST_DID_TELESHRINE, 369 },
    { QUEST_DID_TELESHRINE, 370 }, { QUEST_DID_TELESHRINE, 371 }, { QUEST_DID_TELESHRINE, 375 }, { QUEST_DID_TELESHRINE, 376 },
    { QUEST_DID_TELESHRINE, 377 }, { QUEST_DID_TELESHRINE, 379 }, { QUEST_DID_TELESHRINE, 380 }, { QUEST_DID_TELESHRINE, 381 },
    { QUEST_DID_TELESHRINE, 383 }, { QUEST_DID_TELESHRINE, 384 }, { QUEST_DID_TELESHRINE, 385 }, { QUEST_DID_TELESHRINE, 387 },
    { QUEST_DID_TELESHRINE, 388 }, { QUEST_DID_TELESHRINE, 389 }, { QUEST_DID_TELESHRINE, 391 }, { QUEST_DID_TELESHRINE, 392 },
    { QUEST_DID_TELESHRINE, 393 }, { QUEST_DID_TELESHRINE, 395 }, { QUEST_DID_TELESHRINE, 396 }, { QUEST_DID_TELESHRINE, 397 },
    { QUEST_DID_TELESHRINE, 399 }, { QUEST_DID_TELESHRINE, 400 }, { QUEST_DID_TELESHRINE, 401 }, { QUEST_DID_TELESHRINE, 403 },
    { QUEST_DID_TELESHRINE, 404 }, { QUEST_DID_TELESHRINE, 405 }, { QUEST_DID_TELESHRINE, 407 }, { QUEST_DID_TELESHRINE, 408 },
    { QUEST_DID_TELESHRINE, 409 }, { QUEST_DID_TELESHRINE, 411 }, { QUEST_DID_TELESHRINE, 412 }, { QUEST_DID_TELESHRINE, 413 },
    { QUEST_DID_TELESHRINE, 415 }, { QUEST_DID_TELESHRINE, 416 }, { QUEST_DID_TELESHRINE, 417 }, { QUEST_DID_TELESHRINE, 419 },
    { QUEST_DID_TELESHRINE, 420 }, { QUEST_DID_TELESHRINE, 421 }, { QUEST_DID_TELESHRINE, 423 }, { QUEST_DID_TELESHRINE, 424 },
    { QUEST_DID_TELESHRINE, 425 }, { QUEST_DID_TELESHRINE, 427 }, { QUEST_DID_TELESHRINE, 428 }, { QUEST_DID_TELESHRINE, 429 },
    { QUEST_DID_TELESHRINE, 431 }, { QUEST_DID_TELESHRINE, 432 }, { QUEST_DID_TELESHRINE, 433 }, { QUEST_DID_TELESHRINE, 434 },
    { QUEST_DID_TELESHRINE, 436 }, { QUEST_DID_TELESHRINE, 437 }, { QUEST_DID_TELESHRINE, 438 }, { QUEST_DID_TELESHRINE, 440 },
    { QUEST_DID_TELESHRINE, 441 }, { QUEST_DID_TELESHRINE, 442 }, { QUEST_DID_TELESHRINE, 444 }, { QUEST_DID_TELESHRINE, 445 },
    { QUEST_DID_TELESHRINE, 449 }, { QUEST_DID_TELESHRINE, 472 }, { QUEST_DID_TELESHRINE, 473 }, { QUEST_DID_TELESHRINE, 474 },
    { QUEST_DID_TELESHRINE, 475 }, { QUEST_DID_TELESHRINE, 476 }, { QUEST_DID_TELESHRINE, 477 }, { QUEST_DID_TELESHRINE, 478 },
    { QUEST_DID_TELESHRINE, 479 }, { QUEST_DID_TELESHRINE, 480 },
};
static const int NUM_QUEST_DECORATION_DEFS = (int)(sizeof(g_questDecorationDefs) / sizeof(g_questDecorationDefs[0]));

// True while the quest still has something to do in the world.
static inline bool QuestNeedsTargets(int questId, double progress, double needed) {
    return questId >= 0 && !(needed > 0 && progress >= needed);
}

static inline void ResolveQuestObjIndex(const char* objName, int objIdx) {
    if (!objName) return;
    for (int i = 0; i < NUM_QUEST_TARGET_DEFS; i++) {
        if (strcmp(g_questTargetDefs[i].objName, objName) == 0) g_questTargetDefs[i].objIndex = objIdx;
    }
    for (int i = 0; i < NUM_QUEST_ONLY_OBJ_DEFS; i++) {
        if (strcmp(g_questOnlyObjDefs[i].objName, objName) == 0) g_questOnlyObjDefs[i].objIndex = objIdx;
    }
}

// Quest that a world object serves, or QUEST_NONE. needMet(QuestTargetNeed) checks the instance and is only
// called for a condition other than QT_ANY.
template <typename NeedFn>
static int FindQuestForObject(int objIdx, const int* questIds, int questCount, NeedFn needMet) {
    if (objIdx < 0) return QUEST_NONE;
    for (int i = 0; i < NUM_QUEST_TARGET_DEFS; i++) {
        const QuestTargetDef& def = g_questTargetDefs[i];
        if (def.objIndex != objIdx) continue;
        for (int q = 0; q < questCount; q++) {
            if (questIds[q] == def.questId && (def.need == QT_ANY || needMet(def.need))) return def.questId;
        }
    }
    return QUEST_NONE;
}

// Quest that a castle decoration serves, or QUEST_NONE.
static inline int FindQuestForDecoration(int did, const int* questIds, int questCount) {
    for (int i = 0; i < NUM_QUEST_DECORATION_DEFS; i++) {
        if (g_questDecorationDefs[i].did != did) continue;
        for (int q = 0; q < questCount; q++) {
            if (questIds[q] == g_questDecorationDefs[i].questId) return questIds[q];
        }
    }
    return QUEST_NONE;
}
