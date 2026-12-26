#pragma once
// Authoritative 0..30 god IDs extracted directly from gml_Script_scr_GodName (exe+0x619fab0)
// in SiralimUltimate.exe. Both global.emblems[0..30] and scr_LangGod / obj_blessinglist
// use these exact 0-based IDs.

static const int GOD_COUNT = 31;

static const char* const kGodExtTags[GOD_COUNT] = {
    "L_SURATHLI_EXT",   // 0
    "L_EREBYSS_EXT",    // 1
    "L_MERAXIS_EXT",    // 2
    "L_ZONTE_EXT",      // 3
    "L_VULCANAR_EXT",   // 4
    "L_AEOLIAN_EXT",    // 5
    "L_AZURAL_EXT",     // 6
    "L_TARTARITH_EXT",  // 7
    "L_REGALIS_EXT",    // 8
    "L_YSEROS_EXT",     // 9
    "L_LISTER_EXT",     // 10
    "L_FRIDEN_EXT",     // 11
    "L_VERTRAAG_EXT",   // 12
    "L_TORUN_EXT",      // 13
    "L_GONFURIAN_EXT",  // 14
    "L_TENEBRIS_EXT",   // 15
    "L_VENEDON_EXT",    // 16
    "L_APOCRANOX_EXT",  // 17
    "L_PERDITION_EXT",  // 18
    "L_MORTEM_EXT",     // 19
    "L_AURUM_EXT",      // 20
    "L_CALIBAN_EXT",    // 21
    "L_ALEXANDRIA_EXT", // 22
    "L_ANNELTHA_EXT",   // 23
    "L_ARIAMAKI_EXT",   // 24
    "L_GENAROS_EXT",    // 25
    "L_MUSE_EXT",       // 26
    "L_RECLUSA_EXT",    // 27
    "L_4080_EXT",       // 28
    "L_SHALLAN_EXT",    // 29
    "L_TMERE_MRGO_EXT"  // 30
};

static const char* const kGodNamesEn[GOD_COUNT] = {
    "Surathli, Goddess of Light",       // 0
    "Erebyss, Goddess of Darkness",     // 1
    "Meraxis, God of Bliss",            // 2
    "Zonte, God of Wisdom",             // 3
    "Vulcanar, God of Fire",            // 4
    "Aeolian, God of Wind",             // 5
    "Azural, God of Frost",             // 6
    "Tartarith, God of Punishment",     // 7
    "Regalis, God of Poison",           // 8
    "Yseros, Goddess of Illusion",      // 9
    "Lister, God of Fortune",           // 10
    "Friden, God of the Sea",           // 11
    "Vertraag, God of Time",            // 12
    "Torun, God of Anger",              // 13
    "Gonfurian, God of War",            // 14
    "Tenebris, God of Shadow",          // 15
    "Venedon, God of Discord",          // 16
    "Apocranox, God of the Hunt",       // 17
    "Perdition, God of Extinction",     // 18
    "Mortem, God of Blood",             // 19
    "Aurum, God of Vanity",             // 20
    "Caliban, God of Dreams",           // 21
    "Alexandria, God of Falsity",       // 22
    "Anneltha, Goddess of Earth",       // 23
    "Ariamaki, God of Balance",         // 24
    "Genaros, God of Strife",           // 25
    "Muse, God of Creation",            // 26
    "Reclusa, Goddess of Uncertainty",  // 27
    "4080, God of Science",             // 28
    "Shallan, Goddess of Prophecy",     // 29
    "T'mere M'rgo, God of Fusion"       // 30
};

static inline const char* GetGodNameEnglish(int godId) {
    if (godId < 0 || godId >= GOD_COUNT) return nullptr;
    return kGodNamesEn[godId];
}
