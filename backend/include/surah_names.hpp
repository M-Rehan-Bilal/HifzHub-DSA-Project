#pragma once

#include <array>
#include <cstddef>

// Names of Surahs 78 to 114, indexed by Surah number.
// Indexes 0 to 77 are unused and left empty.
inline const std::array<const char *, 115> SURAH_NAMES = []
{
    std::array<const char *, 115> names{};
    names[78] = "An-Naba";
    names[79] = "An-Nazi'at";
    names[80] = "Abasa";
    names[81] = "At-Takwir";
    names[82] = "Al-Infitar";
    names[83] = "Al-Mutaffifin";
    names[84] = "Al-Inshiqaq";
    names[85] = "Al-Buruj";
    names[86] = "At-Tariq";
    names[87] = "Al-A'la";
    names[88] = "Al-Ghashiyah";
    names[89] = "Al-Fajr";
    names[90] = "Al-Balad";
    names[91] = "Ash-Shams";
    names[92] = "Al-Layl";
    names[93] = "Ad-Duha";
    names[94] = "Ash-Sharh";
    names[95] = "At-Tin";
    names[96] = "Al-Alaq";
    names[97] = "Al-Qadr";
    names[98] = "Al-Bayyinah";
    names[99] = "Az-Zalzalah";
    names[100] = "Al-Adiyat";
    names[101] = "Al-Qari'ah";
    names[102] = "At-Takathur";
    names[103] = "Al-Asr";
    names[104] = "Al-Humazah";
    names[105] = "Al-Fil";
    names[106] = "Quraysh";
    names[107] = "Al-Ma'un";
    names[108] = "Al-Kawthar";
    names[109] = "Al-Kafirun";
    names[110] = "An-Nasr";
    names[111] = "Al-Masad";
    names[112] = "Al-Ikhlas";
    names[113] = "Al-Falaq";
    names[114] = "An-Nas";
    return names;
}();