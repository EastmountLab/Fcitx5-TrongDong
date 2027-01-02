/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "auto-keymap/codec-inventory.h"
#include "canonical.hpp"
#include "codec.hpp"
#include "keymap.hpp"
#include "lexicon.hpp"
#include "profiles.hpp"
#include "runtime.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <string_view>

using namespace std::string_view_literals;

#define CHECK(test)                                                                                \
    do {                                                                                           \
        if (!(test)) {                                                                             \
            std::cerr << "line " << __LINE__ << ": " << #test << '\n';                             \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (false)

namespace {
TdBytes bytes(std::string_view value) { return {value.data(), value.size()}; }
struct Fixture {
    std::unique_ptr<TdEngine, decltype(&td_engine_free)> engine{td_engine_new(), td_engine_free};
    std::unique_ptr<TdContext, decltype(&td_context_free)> context{td_context_new(),
                                                                   td_context_free};
    TdConfig config{};
    Fixture() {
        config.macros_auto = 1;
#if TD_WITH_EBPF
        config.fallback = 1;
#endif
    }
    void configure() { CHECK(td_engine_configure(engine.get(), &config)); }
    TdPlan key(uint32_t k, std::string_view text = {}, uint32_t cursor = 0, uint32_t anchor = 0,
               uint32_t flags = TD_FOCUS | TD_PREEDIT, uint64_t revision = 0,
               std::string_view app = "editor") {
        const TdFrame frame{bytes(app), bytes(text), cursor, anchor, flags, revision};
        TdPlan plan{};
        CHECK(td_step_bridge(engine.get(), context.get(), &frame, k, &plan));
        CHECK(plan.commit_len <= sizeof plan.commit);
        CHECK(plan.preedit_len <= sizeof plan.preedit);
        return plan;
    }
    std::string feed(std::string_view keys) {
        std::string result;
        for (const unsigned char k : keys) {
            const auto p = key(k);
            CHECK(p.consume != 0);
            CHECK(p.erase == 0);
            result.append(p.commit, p.commit_len);
        }
        return result;
    }
};
std::string_view committed(const TdPlan& p) { return {p.commit, p.commit_len}; }
std::string_view shown(const TdPlan& p) { return {p.preedit, p.preedit_len}; }

void preeditOrder() {
    for (bool segmented : {false, true}) {
        Fixture f;
        f.config.auto_segment = segmented;
        f.configure();
        CHECK(f.feed("  tieengs,  vieetj!  ") == "  tiếng,  việt!  ");
        CHECK(f.key(TD_FLUSH).consume == 0);
        CHECK(f.key(8).consume == 0);
        CHECK(f.key(TD_ESCAPE).consume == 0);
        CHECK(f.key('a').consume == 1);
        CHECK(f.key(TD_ESCAPE).consume == 1);
        CHECK(shown(f.key(TD_FLUSH)).empty());
        CHECK(f.feed("aaa ") == "aa ");
    }
    Fixture f;
    f.configure();
    CHECK(f.feed(std::string(129, 'b') + ' ') == std::string(129, 'b') + ' ');
}

void mixedTelex() {
    for (const uint8_t restore : {BRONZECORE_ON_COMMIT, BRONZECORE_IMMEDIATE}) {
        Fixture f;
        f.config.spell = BRONZECORE_RELAXED;
        f.config.restore = restore;
        f.configure();
        CHECK(f.feed("buzz express car tieengs vieetj ") == "buzz express cả tiếng việt ");
        CHECK(f.feed("BUZZ EXPRESS CAR ") == "BUZZ EXPRESS CẢ ");
        CHECK(f.feed("asz ass aaa ") == "a as aa ");
        CHECK(f.feed("buzzard expressway ") == "buzzard expressway ");
        CHECK(f.feed("boot root loot boots roojt tieets ") == "boot root loot bốt rột tiết ");
        CHECK(f.feed("BooT thichs ") == "BooT thích ");
    }
}

void settlePreedit() {
    Fixture f;
    f.config.spell = BRONZECORE_RELAXED;
    f.config.restore = BRONZECORE_IMMEDIATE;
    f.configure();
    CHECK(f.feed("boot").empty());
    const auto settled = f.key(TD_SETTLE);
    CHECK(committed(settled) == "boot" && shown(settled).empty());
    CHECK(committed(f.key(TD_SETTLE)).empty());
    CHECK(f.feed("boot ") == "boot ");

    CHECK(f.feed("roojt").empty());
    CHECK(committed(f.key(TD_SETTLE)) == "rột");

    CHECK(f.feed("tieengs").empty());
    CHECK(committed(f.key(TD_DISCARD)).empty());
    CHECK(committed(f.key(TD_SETTLE)).empty());
}

void passthroughEchoGate() {
#if TD_WITH_EBPF
    constexpr auto flags = TD_FOCUS | TD_PREEDIT | TD_SURROUNDING | TD_SERIAL_ECHO;
    Fixture f;
    f.config.mode = 2;
    f.configure();
    const TdFrame before{bytes("editor"), bytes(""), 0, 0, flags, 1};
    TdPlan literal{};
    CHECK(td_step_bridge(f.engine.get(), f.context.get(), &before, 'o', &literal));
    CHECK(literal.from_ebpf && literal.consume && literal.commit_len == 1 &&
          literal.commit[0] == 'o' && literal.erase == 0);
    CHECK(td_arm_literal_echo(f.context.get(), &before, 'o'));
    // A key arriving before the app snapshot contains the passed-through
    // literal must wait instead of planning an edit against stale text.
    TdPlan stale{};
    CHECK(td_step_bridge(f.engine.get(), f.context.get(), &before, 'f', &stale));
    CHECK(stale.wait_snapshot && !stale.consume && !stale.erase && stale.commit_len == 0);
    // Once the surrounding snapshot confirms the literal, the transform
    // plans against the real app text.
    const TdFrame after{bytes("editor"), bytes("o"), 1, 1, flags, 2};
    TdPlan fresh{};
    CHECK(td_step_bridge(f.engine.get(), f.context.get(), &after, 'f', &fresh));
    CHECK(fresh.from_ebpf && fresh.consume && fresh.erase == 1 && committed(fresh) == "ò");
#endif
}

void escapedRestoreBaseline() {
    Fixture f;
    f.config.spell = BRONZECORE_RELAXED;
    f.config.restore = BRONZECORE_IMMEDIATE;
    f.configure();
    CHECK(f.feed("ass").empty());
    CHECK(shown(f.key(TD_RAW_ESCAPE)) == "as");
    CHECK(committed(f.key(TD_SETTLE)) == "as");

    CHECK(f.feed("aass").empty());
    CHECK(committed(f.key(TD_RAW)) == "âs");
    td_context_reset(f.context.get());
    CHECK(f.feed("assistant ") == "assistant ");
    CHECK(f.feed("asss ") == "ass ");
    CHECK(f.feed("asssq ") == "assq ");
    CHECK(f.feed("aasss").empty());
    CHECK(shown(f.key(TD_RAW_ESCAPE)) == "âss");
    CHECK(committed(f.key(TD_SETTLE)) == "âss");

    f.config.nfd = 1;
    f.configure();
    CHECK(f.feed("aass").empty());
    CHECK(shown(f.key(TD_RAW_ESCAPE)) == "a\u0302s");
    CHECK(committed(f.key(TD_SETTLE)) == "a\u0302s");
}

void singleLettersAndPrefixes() {
    for (const uint8_t spell : {BRONZECORE_STRICT, BRONZECORE_RELAXED}) {
        for (const bool segmented : {false, true}) {
            Fixture telex;
            telex.config.spell = spell;
            telex.config.restore = BRONZECORE_IMMEDIATE;
            telex.config.auto_segment = segmented;
            telex.configure();
            CHECK(telex.feed("aa aw ee oo ow uw dd ") == "â ă ê ô ơ ư đ ");
            telex.feed("ta");
            CHECK(shown(telex.key('w')) == "tă");
            CHECK(telex.feed("ng ") == "tăng ");

            Fixture vni;
            vni.config.map = 1;
            vni.config.spell = spell;
            vni.config.restore = BRONZECORE_IMMEDIATE;
            vni.config.auto_segment = segmented;
            vni.configure();
            CHECK(vni.feed("a6 a8 a65 d9 ") == "â ă ậ đ ");
            vni.feed("da6");
            CHECK(shown(vni.key('9')) == "đâ");
            CHECK(vni.feed("u ") == "đâu ");
            if (!segmented)
                CHECK(vni.feed("da69 ") == "da69 ");
        }
    }
}

void telexPresets() {
    for (bool segmented : {false, true}) {
        Fixture simple;
        simple.config.auto_segment = segmented;
        simple.configure();
        CHECK(simple.feed("w W [ ] { } uw ow aw ") == "w W [ ] { } ư ơ ă ");

        Fixture full;
        full.config.map = td::mapTelex;
        full.config.auto_segment = segmented;
        full.configure();
        CHECK(full.feed("w W [ ] { } uw ow aw ") == "ư Ư ơ ư Ơ Ư ư ơ ă ");
        CHECK(full.feed("t[i wows ww [[ ]] {{ }} ") == "tơi ướ w [ ] { } ");
        CHECK(shown(full.key('w')) == "ư");
        CHECK(shown(full.key(TD_RAW_ESCAPE)) == "w");
        CHECK(shown(full.key(TD_RAW_ESCAPE)).empty());
        CHECK(shown(full.key('[')) == "ơ");
        CHECK(shown(full.key(8)).empty());
    }
}

void mixedKeymaps() {
    for (const auto map : {1, 2, 3, 4, 5}) {
        Fixture f;
        f.config.map = map;
        f.config.spell = BRONZECORE_RELAXED;
        f.config.restore = BRONZECORE_IMMEDIATE;
        // Custom: o→ô, e→ê, q clears tone; k/m/v carry distinct tones.
        if (map == 5)
            f.config.custom = bytes("876f 5465 0071 1076 306d 406b");
        f.configure();
        switch (map) {
        case 1:
            CHECK(f.feed("boot bu00 o10 bo6t1 ") == "boot bu00 o bốt ");
            break;
        case 2:
            CHECK(f.feed("boot bu00 o'0 bo^t' ") == "boot bu00 o bốt ");
            break;
        case 3:
        case 4:
            CHECK(f.feed("buzz express boot boots bo6t1 ") == "buzz express boot bốt bốt ");
            break;
        case 5:
            CHECK(f.feed("buqq ovq boot bootv ekpmevv ") == "buqq o boot bốt ekpmevv ");
            break;
        }
    }
}

void restoreEscape() {
    for (const bool segmented : {false, true}) {
        Fixture f;
        f.config.auto_segment = segmented;
        f.configure();
        CHECK(!f.key(TD_RAW_ESCAPE).consume);
        CHECK(f.feed("car").empty());
        const auto first = f.key(TD_RAW_ESCAPE);
        CHECK(first.consume && shown(first) == "car" && committed(first).empty());
        const auto second = f.key(TD_RAW_ESCAPE);
        CHECK(second.consume && shown(second).empty() && committed(second).empty());
        CHECK(!f.key(TD_RAW_ESCAPE).consume);
        CHECK(f.feed("car").empty());
        CHECK(shown(f.key(TD_RAW_ESCAPE)) == "car");
        CHECK(shown(f.key('s')) == "cars");
        CHECK(shown(f.key(8)) == "car");
        CHECK(shown(f.key(TD_RAW_ESCAPE)) == "car");
        CHECK(committed(f.key(' ')) == "car ");
        CHECK(f.feed("car").empty());
        CHECK(committed(f.key(TD_RAW)) == "car");
        (void)f.key(' ');
        CHECK(f.feed("car").empty());
        CHECK(f.key(TD_ESCAPE).consume);
        CHECK(shown(f.key(TD_FLUSH)).empty());
    }
    Fixture f;
    f.config.mode = 1;
    f.configure();
    constexpr auto flags = TD_PREEDIT | TD_SURROUNDING | TD_FOCUS;
    CHECK(committed(f.key('a', "", 0, 0, flags)) == "a");
    CHECK(committed(f.key('s', "a", 1, 1, flags)) == "á");
    const auto restore = f.key(TD_RAW_ESCAPE, "á", 1, 1, flags);
    CHECK(restore.consume && restore.erase == 1 && committed(restore) == "as");
    CHECK(!f.key(TD_RAW_ESCAPE, "as", 2, 2, flags).consume);
}

void ownedSuffixOnly() {
    Fixture f;
    f.config.mode = 1;
    f.configure();
    constexpr auto flags = TD_PREEDIT | TD_SURROUNDING | TD_FOCUS;
    auto p = f.key('a', "🙂 ", 2, 2, flags);
    CHECK(p.erase == 0 && committed(p) == "a");
    p = f.key('s', "🙂 a", 3, 3, flags);
    CHECK(p.erase == 1 && committed(p) == "á");
    // An unrelated selection, cursor move, or stale echo cannot authorize an erase.
    for (const auto sample : {"🙂 a", "🙂 x"}) {
        p = f.key('f', sample, 3, 2, flags);
        CHECK(p.erase == 0 && !p.surrounding_edit);
    }
}

void delayedAndroidSurrounding() {
    Fixture f;
    f.config.mode = 1;
    f.configure();
    constexpr uint32_t base = TD_FOCUS | TD_PREEDIT | TD_ANDROID_EDITOR;
    // Even if the initial snapshot exists, typing a new word cannot wait
    // for a fresh editor read after every key.
    CHECK(shown(f.key('t', "", 0, 0, base | TD_SURROUNDING, 1)) == "t");
    TdPlan result{};
    for (const unsigned char k : "ieengs"sv) {
        result = f.key(k, "", 0, 0, base);
        CHECK(result.consume && !result.wait_snapshot && !result.erase && !result.erase_after);
    }
    CHECK(shown(result) == "tiếng");
    CHECK(committed(f.key(' ', "", 0, 0, base)) == "tiếng ");

    // Reopening an already committed word still uses a verified snapshot.
    const auto edit = f.key('s', "ban", 3, 3, base | TD_SURROUNDING, 2);
    CHECK(edit.surrounding_edit && edit.erase && !edit.wait_snapshot);

    // With no snapshot, do not guess how to erase a neighboring word.
    Fixture missing;
    missing.config.mode = 1;
    missing.configure();
    result = missing.key('s', "ban", 3, 3, base);
    CHECK(result.consume && !result.wait_snapshot && !result.erase && shown(result) == "s");
}

void surroundingMissingEcho() {
    constexpr auto available = TD_PREEDIT | TD_SURROUNDING | TD_FOCUS;
    constexpr auto temporarilyMissing = TD_PREEDIT | TD_FOCUS;
    for (bool segmented : {false, true}) {
        Fixture boundary;
        boundary.config.mode = 1;
        boundary.config.auto_segment = segmented;
        boundary.configure();
        CHECK(committed(boundary.key('a', {}, 0, 0, available)) == "a");
        const auto marked = boundary.key('s', "a", 1, 1, available);
        CHECK(marked.erase == 1 && committed(marked) == "á");
        const auto space = boundary.key(' ', {}, 0, 0, temporarilyMissing);
        CHECK(!space.wait_snapshot && space.erase == 0 && committed(space) == " ");
        const auto next = boundary.key('v', {}, 0, 0, temporarilyMissing);
        CHECK(!next.wait_snapshot && next.erase == 0 && committed(next) == "v");

        for (bool echoed : {false, true}) {
            Fixture f;
            f.config.auto_segment = segmented;
            f.config.mode = 1;
            f.configure();
            CHECK(committed(f.key('t', "", 0, 0, available)) == "t");
            CHECK(committed(f.key('i', "t", 1, 1, available)) == "i");
            CHECK(committed(f.key('e', "ti", 2, 2, available)) == "e");
            const auto shaped = f.key('e', "tie", 3, 3, available);
            CHECK(shaped.erase == 1 && committed(shaped) == "ê");
            const TdFrame reset{bytes("editor"), {}, 0, 0, temporarilyMissing};
            CHECK(td_defer_pending_reset(f.engine.get(), f.context.get(), &reset));
            const TdFrame moved{bytes("other"), {}, 0, 0, temporarilyMissing};
            CHECK(!td_defer_pending_reset(f.engine.get(), f.context.get(), &moved));
            const TdFrame blurred{bytes("editor"), {}, 0, 0, TD_PREEDIT};
            CHECK(!td_defer_pending_reset(f.engine.get(), f.context.get(), &blurred));
            auto p = f.key('n', {}, 0, 0, temporarilyMissing);
            CHECK(p.erase == 0 && p.consume && committed(p) == "n");
            // Replacing the word requires an exact echo.
            p = echoed ? f.key('s', "tiên", 4, 4, available) : f.key('s', "tiê", 3, 3, available);
            if (echoed) {
                CHECK(p.erase == 2 && committed(p) == "ến");
            } else {
                CHECK(p.erase == 0 && !p.surrounding_edit);
            }
        }
    }
}

void surroundingContextSync() {
    Fixture f;
    f.config.mode = 1;
    f.config.map = td::mapTelexVni;
    f.configure();
    constexpr auto flags = TD_FOCUS | TD_PREEDIT | TD_SURROUNDING;
    CHECK(committed(f.key('v', "\n", 0, 0, flags, 1)) == "v");
    CHECK(committed(f.key('a', "v\n\n", 1, 1, flags, 2)) == "a");
    CHECK(committed(f.key('i', "va\n\n", 2, 2, flags, 3)) == "i");
    const auto tone = f.key('2', "vai\n\n", 3, 3, flags, 4);
    CHECK(tone.consume && tone.surrounding_edit && tone.erase == 2 && committed(tone) == "ài");
}
void parsingAndMacros() {
    const auto lexicon = td::Lexicon::parse("\xef\xbb\xbf# words\r\naccept\ttiếng\r\n"
                                            "keep_raw\tWindows\r\nmacro\txin\t chào\\n\\t\r\n"
                                            "explicit\txin\tXin chào!\r\n");
    CHECK(lexicon == td::Lexicon::parse(lexicon.serialize()));
    CHECK(lexicon.suggestions("ti")[0] == "tiếng");
    CHECK(*lexicon.automatic("xin") == " chào\n\t");
    for (const auto invalid :
         {"macro\tx\tbad\\z", "accept\tx\t", "accept\tx\nkeep_raw\tx", "accept\tx\xc2\xa0"}) {
        bool rejected = false;
        try {
            (void)td::Lexicon::parse(invalid);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        CHECK(rejected);
    }
    Fixture f;
    f.config.lexicon = bytes("macro|xy|Xin chào\nexplicit|xy|Chào!\nkeep_raw|as\n");
    f.configure();
    CHECK(f.feed("xy as ") == "Xin chào as ");
    for (const bool segmented : {false, true}) {
        Fixture keepName;
        keepName.config.auto_segment = segmented;
        keepName.configure();
        CHECK(keepName.key('L').consume && keepName.key('e').consume);
        CHECK(shown(keepName.key('e')) == "Lê");
        keepName.key(TD_DISCARD);
        keepName.config.lexicon = bytes("keep_raw|Lee\nkeep_raw|Sarah\n");
        keepName.configure();
        CHECK(keepName.key('L').consume && keepName.key('e').consume);
        CHECK(shown(keepName.key('e')) == "Lee");
        CHECK(committed(keepName.key(TD_SETTLE)) == "Lee");
        CHECK(keepName.feed("Lee tieengs ") == "Lee tiếng ");
        CHECK(keepName.feed("Sa").empty());
        CHECK(shown(keepName.key('r')) == "Sar");
        CHECK(keepName.feed("ah ") == "Sarah ");
    }
    CHECK(f.feed("xy").empty());
    CHECK(committed(f.key(TD_MACRO)) == "Chào!");
    {
        Fixture macros;
        macros.config.lexicon = bytes("macro\tas\tAUTO RAW\nmacro\tá\tAUTO NFC\n"
                                      "explicit\tas\tEXPLICIT RAW\nexplicit\tá\tEXPLICIT NFC\n");
        macros.configure();
        CHECK(macros.feed("as ") == "AUTO RAW ");
        CHECK(macros.feed("as").empty());
        CHECK(committed(macros.key(TD_MACRO)) == "EXPLICIT RAW");
        macros.config.lexicon = bytes("macro\tas\tAUTO RAW\nexplicit\tá\tEXPLICIT NFC\n");
        macros.configure();
        CHECK(macros.feed("as").empty());
        CHECK(committed(macros.key(TD_MACRO)) == "EXPLICIT NFC");
        macros.config.lexicon = bytes("macro\tá\tAUTO NFC\n");
        macros.configure();
        CHECK(macros.feed("as ") == "á ");
        CHECK(macros.feed("as").empty());
        CHECK(committed(macros.key(TD_MACRO)) == "AUTO NFC");
    }
    f.config.lexicon = bytes("keep_raw\tx\naccept\tx\n");
    CHECK(!td_engine_configure(f.engine.get(), &f.config));
    CHECK(f.feed("xy ") == "Xin chào ");
}

void codecs() {
    std::string storage;
    CHECK(td::projectCodec(td::Codec::Tcvn3, "á €", storage, 24) == "¸ €");
    CHECK(td::projectCodec(td::Codec::Tcvn3, "Á", storage, 24) == "Á");
    CHECK(td::projectCodec(td::Codec::NcrHex, "ấ &", storage, 24) == "&#x1EA5; &#x26;");
    CHECK(td::projectCodec(td::Codec::VietwareX, "ấ", storage, 24) == "áú");
    CHECK(td::projectCodec(td::Codec::Windows1258, "ấ", storage, 24) == "âì");
    CHECK(td::projectCodec(td::Codec::Viscii, "Ẳ", storage, 24) == "Ẳ");
    CHECK(td::projectCodec(td::Codec::Viqr, "ấ?", storage, 24) == "a^'\\?");
    CHECK(td::projectCodec(td::Codec::CUnicode, "ấ", storage, 24) == "\\u1EA5");
    CHECK(td::projectCodec(td::Codec::CUtf8Octal, "ấ", storage, 24) == "\\341\\272\\245");
    CHECK(td::projectCodec(td::Codec::VniWindows, "á", storage, 24) == "aù");
    CHECK(td::projectCodec(td::Codec::VniWindows, "á🙂", storage, 24) == "á🙂");
    CHECK(td::projectCodec(td::Codec::VniWindows, "á", storage, 2) == "á");
    // Native word encoding must match the previous literal projection for
    // every codec, including the separator and any formatter escaping.
    for (size_t codec = 0; codec < td::codecNames.size(); ++codec) {
        Fixture f;
        f.config.codec = static_cast<uint8_t>(codec);
        f.config.lexicon = bytes("macro|xy|Xin chào\nexplicit|xy|Chào!\nkeep_raw|as\n");
        f.configure();
        auto selected = static_cast<td::Codec>(codec);
        const bool nfd = selected == td::Codec::UnicodeNfd;
        for (const auto& [keys, text] :
             {std::pair{"as ", "as "}, std::pair{"tieengs ", nfd ? "tie\u0302\u0301ng " : "tiếng "},
              std::pair{"goox?", nfd ? "go\u0302\u0303?" : "gỗ?"}, std::pair{"xy ", "Xin chào "}}) {
            const std::string expected(td::projectCodec(selected, text, storage, 4096));
            CHECK(f.feed(keys) == expected);
        }
        CHECK(f.feed("xy").empty());
        const std::string expected(td::projectCodec(selected, "Chào!", storage, 4096));
        CHECK(committed(f.key(TD_MACRO)) == expected);
    }
    for (bool segmented : {false, true}) {
        Fixture f;
        f.config.codec = 1;

        f.config.app_profiles = bytes("app_id,mode,encoding\neditor,,VNI Windows\n");
        f.config.auto_segment = segmented;
        f.config.nfd = 1;
        f.configure();
        CHECK(f.feed("as af ") == "aù aø ");
        f.config.app_profiles = bytes("app_id,mode,encoding\neditor,,\n");
        f.configure();
        CHECK(f.feed("as ") == "¸ ");
        f.config.app_profiles = bytes("app_id,mode,encoding\neditor,,something else\n");
#if TD_WITH_EBPF
        CHECK(!td_engine_configure(f.engine.get(), &f.config));
#else
        CHECK(td_engine_configure(f.engine.get(), &f.config));
#endif
        CHECK(f.feed("af ") == "µ ");
    }
    Fixture f;
    f.config.mode = 1;
    f.config.codec = 2;
    f.configure();
    constexpr auto flags = TD_PREEDIT | TD_SURROUNDING | TD_FOCUS;
    CHECK(committed(f.key('a', {}, 0, 0, flags)) == "a");
    const auto acute = f.key('s', "a", 1, 1, flags);
    CHECK(acute.erase == 0 && committed(acute) == "ù");
    const auto stale = f.key('f', "a", 1, 1, flags);
    CHECK(stale.wait_snapshot && stale.erase == 0 && committed(stale).empty());
    const auto grave = f.key('f', "aù", 2, 2, flags);
    CHECK(!grave.wait_snapshot && grave.erase == 1 && committed(grave) == "ø");
}
void strictModesAndNfdEdits() {
    constexpr auto flags = TD_FOCUS | TD_PREEDIT | TD_SURROUNDING;
    Fixture f;
    for (const auto mode : {0, 1}) {
        f.config.mode = mode;
        f.configure();
        td_context_reset(f.context.get());
        const auto available = mode == 0 ? TD_FOCUS | TD_SURROUNDING : TD_FOCUS | TD_PREEDIT;
        const auto p = f.key('a', {}, 0, 0, available);
        CHECK(!p.consume && !p.wait_snapshot && !p.erase && shown(p).empty() &&
              committed(p).empty());
    }
#if TD_WITH_EBPF
    // eBPF delivery needs neither preedit nor surrounding-text capability.
    f.config.mode = 2;
    f.configure();
    td_context_reset(f.context.get());
    const auto ebpf = f.key('a', {}, 0, 0, TD_FOCUS);
    CHECK(ebpf.consume && ebpf.erase == 0 && committed(ebpf) == "a");
    const auto ebpfAcute = f.key('s', {}, 0, 0, TD_FOCUS);
    CHECK(ebpfAcute.consume && ebpfAcute.erase == 1 && committed(ebpfAcute) == "á");
    td_context_reset(f.context.get());
    CHECK(committed(f.key('a', {}, 0, 0, TD_FOCUS)) == "a");
    const auto existingErase = f.key(8, {}, 0, 0, TD_FOCUS);
    CHECK(existingErase.consume && existingErase.from_ebpf && existingErase.erase == 1);
    Fixture repertoire;
    repertoire.config.mode = 2;
    repertoire.config.lexicon = bytes(R"lexicon(
macro|xy|Xin chào, ĐẤT!
macro|punct|...!? 123
)lexicon");
    repertoire.configure();
    const auto expand = [&](std::string_view keys) {
        for (const unsigned char key : keys)
            CHECK(repertoire.key(key, {}, 0, 0, TD_FOCUS).consume);
        return repertoire.key(' ', {}, 0, 0, TD_FOCUS);
    };
    CHECK(committed(expand("xy")) == "Xin chào, ĐẤT! ");
    CHECK(committed(expand("punct")) == "...!? 123 ");
    repertoire.config.codec = 3;
    repertoire.configure();
    const auto normalizedMacro = expand("xy");
    CHECK(normalizedMacro.consume && normalizedMacro.from_ebpf &&
          td::canonicalEqual(committed(normalizedMacro), "Xin chào, ĐẤT! "));
    CHECK(committed(repertoire.key('a', {}, 0, 0, TD_FOCUS)) == "a");
    const auto fullCluster = repertoire.key('s', {}, 0, 0, TD_FOCUS);
    CHECK(fullCluster.consume && fullCluster.from_ebpf && fullCluster.erase &&
          td::canonicalEqual(committed(fullCluster), "á"));
    repertoire.config.app_profiles = bytes("app_id,erase\neditor,Scalar\n");
    repertoire.configure();
    td_context_reset(repertoire.context.get());
    CHECK(committed(repertoire.key('a', {}, 0, 0, TD_FOCUS)) == "a");
    const auto unfiltered = repertoire.key('s', {}, 0, 0, TD_FOCUS);
    CHECK(unfiltered.consume && unfiltered.from_ebpf && !unfiltered.erase &&
          committed(unfiltered) == "\u0301");
    constexpr auto offline = TD_FOCUS | TD_PREEDIT | TD_DAEMON_UNAVAILABLE;
    const auto firstFallback = f.key('b', {}, 0, 0, offline);
    CHECK(shown(firstFallback) == "b" && committed(firstFallback).empty() && !firstFallback.erase);
    // Becoming ready doesn't migrate an unfinished word away from Preedit.
    CHECK(shown(f.key('a', {}, 0, 0, TD_FOCUS | TD_PREEDIT)) == "ba");
    CHECK(committed(f.key(' ', {}, 0, 0, TD_FOCUS | TD_PREEDIT)) == "ba ");
    const TdFrame ready{bytes("editor"), {}, 0, 0, TD_FOCUS | TD_PREEDIT};
    CHECK(td_lane(f.engine.get(), f.context.get(), &ready) == 2U);
    td_context_reset(f.context.get());
    const auto unavailable = f.key('a', {}, 0, 0, TD_FOCUS | TD_DAEMON_UNAVAILABLE);
    CHECK(!unavailable.consume && committed(unavailable).empty() && shown(unavailable).empty());
    f.config.fallback = 0;
    f.configure();
    td_context_reset(f.context.get());
    CHECK(!f.key('a', {}, 0, 0, offline).consume);
    CHECK(!f.key(8, {}, 0, 0, offline).consume);

    f.config.app_profiles = bytes("app_id,mode,encoding,fallback\neditor,,,Surrounding\n");
    f.configure();
    td_context_reset(f.context.get());
    const auto offlineSurrounding = flags | TD_DAEMON_UNAVAILABLE;
    const auto fallbackWord = f.key('a', "", 0, 0, offlineSurrounding);
    CHECK(fallbackWord.surrounding_edit && committed(fallbackWord) == "a");
    const auto fallbackTone = f.key('s', "a", 1, 1, offlineSurrounding);
    CHECK(fallbackTone.erase == 1 && !fallbackTone.from_ebpf && committed(fallbackTone) == "á");
    const auto fallbackBoundary = f.key(' ', "á", 1, 1, flags);
    CHECK(!fallbackBoundary.from_ebpf && committed(fallbackBoundary) == " ");
    f.config.app_profiles = bytes("app_id,mode,encoding,fallback\neditor,,,\n");
    f.configure();
    td_context_reset(f.context.get());
    CHECK(!f.key('a', {}, 0, 0, offlineSurrounding).consume);
    f.config.app_profiles = {};
#endif
    f.config.mode = 1;
    f.config.codec = 3;
    for (const bool segmented : {false, true}) {
        f.config.auto_segment = segmented;
        f.configure();
        td_context_reset(f.context.get());
        CHECK(committed(f.key('a', "🙂-", 1, 1, flags)) == "a");
        const auto acute = f.key('s', "🙂a-", 2, 2, flags);
        CHECK(acute.erase == 0 && committed(acute) == "\u0301");
        const auto stale = f.key('f', "🙂a-", 2, 2, flags);
        CHECK(stale.wait_snapshot && !stale.erase && committed(stale).empty());
        const auto grave = f.key('f', "🙂a\u0301-", 3, 3, flags);
        CHECK(!grave.wait_snapshot && grave.erase == 1 && committed(grave) == "\u0300");
        const auto backspace = f.key(8, "🙂a\u0300-", 3, 3, flags);
        CHECK(backspace.erase == 1 && committed(backspace) == "\u0301");
        const auto cancel = f.key(TD_ESCAPE, "🙂a\u0301-", 3, 3, flags);
        CHECK(cancel.consume && cancel.erase == 2 && committed(cancel).empty());
        const auto serial = flags | TD_SERIAL_ECHO;
        const auto append = f.key('a', "🙂a\u0301-", 3, 3, serial);
        CHECK(append.consume && !append.erase && committed(append) == "a");
        const auto unconfirmed = f.key('f', "🙂a\u0301-", 3, 3, serial);
        CHECK(unconfirmed.wait_snapshot && !unconfirmed.erase && committed(unconfirmed).empty());
        const auto change = f.key('f', "🙂a-", 2, 2, serial);
        CHECK(change.erase == 0 && committed(change) == "\u0300");
    }
}
void coldSurroundingStart() {
    constexpr auto absent = TD_FOCUS | TD_SERIAL_ECHO;
    constexpr auto valid = absent | TD_SURROUNDING;
    for (const bool segmented : {false, true}) {
        for (const bool nfd : {false, true}) {
            Fixture f;
            f.config.mode = 1;
            f.config.map = 1;
            f.config.auto_segment = segmented;
            f.config.codec = nfd ? 3 : 0;
            f.configure();
            CHECK(!f.key('t', {}, 0, 0, absent, 0).consume);
            CHECK(!f.key('a', {}, 0, 0, absent, 0).consume);
            const auto joined = f.key('i', "🙂 ta-right", 4, 4, valid, 1);
            CHECK(joined.consume && !joined.erase && committed(joined) == "i");
            const auto tone = f.key('5', "🙂 tai-right", 5, 5, valid, 2);
            CHECK(tone.consume && tone.erase == (nfd ? 1U : 2U) &&
                  committed(tone) == (nfd ? "\u0323i" : "ại"));
        }
    }
    {
        Fixture firstWord;
        firstWord.config.mode = 1;
        firstWord.config.map = td::mapTelexVni;
        firstWord.configure();
        constexpr auto absent = TD_FOCUS | TD_PREEDIT;
        CHECK(!firstWord.key('v', {}, 0, 0, absent, 1).consume);
        CHECK(!firstWord.key('a', {}, 0, 0, absent, 1).consume);
        CHECK(!firstWord.key('i', {}, 0, 0, absent, 1).consume);
        const auto tone = firstWord.key('2', {}, 0, 0, absent, 1);
        CHECK(tone.consume && tone.surrounding_edit && tone.erase == 3 && committed(tone) == "vài");
    }
    Fixture waiting;
    waiting.config.mode = 1;
    waiting.config.map = 1;
    waiting.configure();
    CHECK(!waiting.key('t', {}, 0, 0, absent, 1).consume);
    CHECK(!waiting.key('a', "", 0, 0, valid, 2).consume);
    CHECK(!waiting.key('i', "t", 1, 1, valid, 3).consume);
    const auto held = waiting.key('5', "ta", 2, 2, valid, 4);
    CHECK(held.wait_snapshot && !held.erase && committed(held).empty());
    const auto received = waiting.key('5', "tai", 3, 3, valid, 5);
    CHECK(received.consume && received.erase == 2 && committed(received) == "ại");

    Fixture moved;
    moved.config.mode = 1;
    moved.config.map = 1;
    moved.configure();
    moved.key('t', {}, 0, 0, absent, 0);
    moved.key('a', "A t!", 3, 3, valid, 1);
    const auto different = moved.key('5', "B ta!", 4, 4, valid, 2);
    CHECK(!different.consume && !different.erase);
    moved.key(' ', {}, 0, 0, absent, 2);
    CHECK(!moved.key('t', {}, 0, 0, absent, 2).consume);
    const auto insideOtherWord = moved.key('5', "other-tx", 7, 7, valid, 3);
    CHECK(!insideOtherWord.consume && !insideOtherWord.erase);

    Fixture modeSwitch;
    modeSwitch.config.mode = 1;
    modeSwitch.config.map = 1;
    modeSwitch.configure();
    modeSwitch.key('t', {}, 0, 0, absent, 0);
    const TdFrame frame{bytes("editor"), {}, 0, 0, TD_FOCUS | TD_PREEDIT};
    CHECK(td_choose_mode(modeSwitch.engine.get(), modeSwitch.context.get(), &frame, 0));
    CHECK(shown(modeSwitch.key('a')) == "a");
}

void inlineCompletion() {
    constexpr auto flags = TD_FOCUS | TD_SURROUNDING | TD_SERIAL_ECHO;
    {
        Fixture preedit;
        preedit.configure();
        CHECK(shown(preedit.key('a', "abc", 3, 1, flags | TD_PREEDIT, 1)) == "a");
        const auto continued = preedit.key('s', "abcd", 4, 1, flags | TD_PREEDIT, 2);
        CHECK(continued.consume && shown(continued) == "á" && !continued.erase &&
              !continued.wait_snapshot && !continued.replace_selection);
    }
#if TD_WITH_EBPF
    {
        Fixture ebpf;
        ebpf.config.mode = 2;
        ebpf.configure();
        const auto first = ebpf.key('a', "", 0, 0, flags, 1);
        CHECK(first.consume && first.from_ebpf && committed(first) == "a");
        const auto selected = ebpf.key('s', "abc", 3, 1, flags, 2);
        CHECK(selected.consume && selected.from_ebpf && selected.erase == 1 &&
              committed(selected) == "á" && !selected.wait_snapshot &&
              !selected.replace_selection && !selected.surrounding_edit);
    }
#endif
    for (const bool backwards : {false, true}) {
        Fixture f;
        f.config.mode = 1;
        f.configure();
        f.key('a', "🙂-right", 1, 1, flags, 1);
        const auto cursor = backwards ? 5u : 2u;
        const auto anchor = backwards ? 2u : 5u;
        const auto append = f.key('n', "🙂abcé-right", cursor, anchor, flags, 2);
        CHECK(append.replace_selection && append.consume && !append.wait_snapshot &&
              !append.erase && committed(append) == "n");
        const auto repeat = f.key('h', "🙂ance-right", 5, 3, flags, 3);
        CHECK(repeat.replace_selection && !repeat.erase && committed(repeat) == "h");
        const auto accent = f.key('s', "🙂anh ấy-right", 4, 7, flags, 4);
        CHECK(accent.replace_selection && accent.wait_snapshot && !accent.erase &&
              committed(accent).empty());
        const auto waiting = f.key('s', "🙂anh ấy-right", 4, 7, flags, 4);
        CHECK(waiting.wait_snapshot && !waiting.replace_selection && !waiting.erase);
        const auto cleared = f.key('s', "🙂anh-right", 4, 4, flags, 5);
        CHECK(cleared.consume && !cleared.replace_selection && cleared.erase == 3 &&
              committed(cleared) == "ánh");
    }
    for (const bool atEnd : {false, true}) {
        Fixture f;
        f.config.mode = 1;
        f.configure();
        const auto dbus = flags | TD_DELETE_SELECTION;
        f.key('a', "🙂-right", 1, 1, dbus, 1);
        const auto edit = f.key('s', "🙂abc-right", atEnd ? 4 : 2, atEnd ? 2 : 4, dbus, 4);
        CHECK(edit.consume && edit.replace_selection && !edit.wait_snapshot &&
              edit.erase == (atEnd ? 3u : 1u) && edit.erase_after == (atEnd ? 0u : 2u) &&
              committed(edit) == "á");
        const auto stale = f.key('f', "🙂abc-right", atEnd ? 4 : 2, atEnd ? 2 : 4, dbus, 4);
        CHECK(stale.wait_snapshot && !stale.erase && !stale.replace_selection);
        const auto echoed = f.key('f', "🙂á-right", 2, 2, dbus, 5);
        CHECK(echoed.consume && echoed.erase == 1 && committed(echoed) == "à");
    }
    for (const auto scenario : {0, 1, 2, 3}) {
        Fixture f;
        f.config.mode = 1;
        f.configure();
        f.key('a', "z-existing", 1, 1, flags, 10);
        TdPlan result{};
        switch (scenario) {
        case 0: // Choosing text already present is not a completion.
            result = f.key('s', "za-existing", 2, 4, flags, 11);
            break;
        case 1: // Completion-looking state with the wrong owned text.
            result = f.key('s', "zbZZ-existing", 2, 4, flags, 11);
            break;
        case 2: // Stale snapshot.
            result = f.key('s', "zaZZ-existing", 2, 4, flags, 10);
            break;
        case 3:
            result = f.key(TD_ESCAPE, "zaZZ-existing", 2, 4, flags, 11);
            break;
        }
        CHECK(!result.replace_selection && !result.erase && !result.consume);
    }
    Fixture f;
    f.config.mode = 1;
    f.config.codec = 3;
    f.configure();
    f.key('a', "", 0, 0, flags, 1);
    f.key('s', "a", 1, 1, flags, 2);
    const auto accent = f.key('f', "ábc", 3, 1, flags, 3);
    CHECK(accent.wait_snapshot && accent.replace_selection);
    const auto normalized = f.key('f', "á", 1, 1, flags, 4);
    CHECK(normalized.erase == 1 && committed(normalized) == "a\u0300");
}

void reopenSurroundingWord() {
    constexpr auto flags = TD_FOCUS | TD_SURROUNDING | TD_SERIAL_ECHO;
    for (const bool segmented : {false, true}) {
        Fixture f;
        f.config.mode = 1;
        f.config.map = 1;
        f.config.auto_segment = segmented;
        f.config.grapheme = 1;
        f.configure();
        const auto reopen = f.key('5', "🙂tiếng Việt", 6, 6, flags, 1);
        CHECK(reopen.consume && reopen.erase == 3 && committed(reopen) == "ệng");
        const auto change = f.key('2', "🙂tiệng Việt", 6, 6, flags, 2);
        CHECK(change.consume && change.erase == 3 && committed(change) == "ềng");
        const auto escaped = f.key(TD_ESCAPE, "🙂tiềng Việt", 6, 6, flags, 3);
        CHECK(escaped.consume && escaped.erase == 3 && committed(escaped) == "ếng");
    }
    Fixture f;
    f.config.mode = 1;
    f.config.map = 1;
    f.configure();
    CHECK(!f.key('5', "tiếng ", 6, 6, flags, 1).erase);
    td_context_reset(f.context.get());
    CHECK(!f.key('5', "abc_tiếng", 9, 9, flags, 1).erase);
    td_context_reset(f.context.get());
    CHECK(!f.key('5', "tiếng", 5, 0, flags, 1).consume);
    CHECK(!f.key('5', "tiếng", 5, 5, TD_FOCUS, 1).consume);
    const auto noCursor = f.key('5', "tiếng", 2, 2, flags, 1);
    CHECK(!noCursor.erase && !noCursor.erase_after);
    td_context_reset(f.context.get());
    const auto positioned = f.key('5', "tiếng", 2, 2, flags | TD_COMMIT_CURSOR, 1);
    CHECK(positioned.consume && positioned.erase == 2 && positioned.erase_after == 3 &&
          positioned.commit_cursor == 2 && committed(positioned) == "tiệng");
    const auto stale = f.key('2', "tiếng", 2, 2, flags | TD_COMMIT_CURSOR, 1);
    CHECK(stale.wait_snapshot && !stale.erase && !stale.erase_after);
    const auto current = f.key('2', "tiệng", 2, 2, flags | TD_COMMIT_CURSOR, 2);
    CHECK(current.consume && current.commit_cursor == 2 && committed(current) == "tiềng");
    td_context_reset(f.context.get());
    const auto leftOnly = f.key('5', "tiếng", 3, 3, flags, 1);
    CHECK(leftOnly.consume && leftOnly.erase == 1 && !leftOnly.erase_after &&
          committed(leftOnly) == "ệ");
    td_context_reset(f.context.get());
    const auto moved = f.key('5', "tiếng nói", 5, 5, flags, 1);
    CHECK(moved.consume && committed(moved) == "ệng");
    const auto secondWord = f.key('5', "tiệng nói", 9, 9, flags, 2);
    CHECK(!secondWord.consume && !secondWord.erase); // Pending echo conflicted with the move.
    const auto afterMove = f.key('5', "tiệng nói", 9, 9, flags, 2);
    CHECK(afterMove.consume && committed(afterMove) == "ọi");
    td_context_reset(f.context.get());
    const auto splitMark = f.key('5', "tie\u0302\u0301ng", 3, 3, flags | TD_COMMIT_CURSOR, 1);
    CHECK(!splitMark.erase && !splitMark.erase_after);
    td_context_reset(f.context.get());
    f.config.codec = 3;
    f.configure();
    const auto mixed = f.key('2', "🙂gô\u0303 -right", 4, 4, flags, 1);
    CHECK(mixed.consume && mixed.erase == 2 && committed(mixed) == "o\u0302\u0300");
}

void normalizedSurrounding() {
    constexpr auto flags = TD_FOCUS | TD_SURROUNDING | TD_SERIAL_ECHO;
    for (const auto segmented : {false, true}) {
        for (const auto mixed : {false, true}) {
            Fixture f;
            f.config.mode = 1;
            f.config.map = 1;
            f.config.codec = 3;
            f.config.grapheme = 1;
            f.config.auto_segment = segmented;
            f.configure();
            CHECK(committed(f.key('g', "🙂-é", 1, 1, flags, 1)) == "g");
            CHECK(committed(f.key('o', "🙂g-é", 2, 2, flags, 2)) == "o");
            const auto shape = f.key('6', "🙂go-é", 3, 3, flags, 3);
            CHECK(shape.erase == 0 && committed(shape) == "\u0302");
            const auto stale = f.key('4', "🙂go-é", 3, 3, flags, 3);
            CHECK(stale.wait_snapshot && !stale.erase);
            const auto tone = f.key('4', "🙂gô-e\u0301", 3, 3, flags, 4);
            CHECK(tone.erase == 1 && committed(tone) == "o\u0302\u0303");
            const auto visible = mixed ? "🙂gô\u0303-e\u0301"sv : "🙂gỗ-é"sv;
            const auto at = mixed ? 4 : 3;
            const auto backspace = f.key(8, visible, at, at, flags, 5);
            CHECK(backspace.erase == (mixed ? 2u : 1u) && committed(backspace) == "o\u0302");
            const auto again = f.key(8, "🙂gô-é", 3, 3, flags, 6);
            CHECK(again.erase == 1 && committed(again) == "o");
            const auto last = f.key(8, "🙂go-é", 3, 3, flags, 7);
            CHECK(last.erase == 1 && committed(last).empty());
        }
    }
    for (const auto mismatched : {"xá-right"sv, "zá-wrong"sv, "zà-right"sv}) {
        Fixture f;
        f.config.mode = 1;
        f.config.codec = 3;
        f.configure();
        CHECK(committed(f.key('a', "z-right", 1, 1, flags, 1)) == "a");
        CHECK(committed(f.key('s', "za-right", 2, 2, flags, 2)) == "\u0301");
        const auto conflict = f.key('f', mismatched, 2, 2, flags, 3);
        CHECK(!conflict.consume && !conflict.erase && committed(conflict).empty());
    }
    Fixture f;
    f.config.mode = 1;
    f.config.codec = 3;
    f.configure();
    f.key('a', "", 0, 0, flags, 1);
    f.key('s', "a", 1, 1, flags, 2);
    const auto unconfirmed = f.key('f', "á", 1, 1, flags, 2);
    CHECK(!unconfirmed.erase && committed(unconfirmed).empty());
}

#if TD_WITH_EBPF
void perAppEraseUnit() {
    constexpr auto header = "app_id,mode,encoding,fallback,keymap,erase\n";
    for (const bool grapheme : {false, true}) {
        Fixture f;
        f.config.mode = 2;
        f.config.codec = 3;
        f.config.nfd = 1;
        f.config.grapheme = grapheme;
        const std::string profile =
            std::string(header) + "editor,,,,," + (grapheme ? "Grapheme" : "Scalar") + "\n";
        f.config.app_profiles = bytes(profile);
        f.configure();
        CHECK(committed(f.key('a', {}, 0, 0, TD_FOCUS)) == "a");
        const auto acute = f.key('s', {}, 0, 0, TD_FOCUS);
        if (grapheme) {
            CHECK(acute.erase == 1 && committed(acute) == "a\u0301");
        } else {
            CHECK(acute.erase == 0 && committed(acute) == "\u0301");
        }
        const auto changed = f.key('f', {}, 0, 0, TD_FOCUS);
        CHECK(changed.erase == 1);
        CHECK(committed(changed) == (grapheme ? "a\u0300" : "\u0300"));
    }
}
#endif

void minimalNfdSuffixEdit() {
    constexpr auto flags = TD_FOCUS | TD_SURROUNDING;
    for (bool segmented : {false, true}) {
        Fixture f;
        f.config.mode = 1;
        f.config.map = 1;
        f.config.codec = 3;
        f.config.auto_segment = segmented;
        f.configure();

        // Only the left-of-cursor suffix can be replaced. The final ng must
        // be inserted again, but neither e nor the already present circumflex.
        const auto add = f.key('1', "tie\u0302ng-right", 6, 6, flags, 1);
        CHECK(add.consume && add.erase == 2 && !add.erase_after);
        CHECK(committed(add) == "\u0301ng");
        const auto change = f.key('2', "tie\u0302\u0301ng-right", 7, 7, flags, 2);
        CHECK(change.consume && change.erase == 3 && !change.erase_after);
        CHECK(committed(change) == "\u0300ng");

        td_context_reset(f.context.get());
        const auto mixed = f.key('1', "tiêng-right", 5, 5, flags, 3);
        CHECK(mixed.consume && mixed.erase == 3 && !mixed.erase_after);
        CHECK(committed(mixed) == "e\u0302\u0301ng");
    }
}

void outputBackspace() {
    for (const bool segmented : {false, true}) {
        for (const auto codec : {0, 3}) {
            Fixture f;
            f.config.auto_segment = segmented;
            f.config.grapheme = 1;
            f.config.map = 1;
            f.config.codec = codec;
            f.configure();
            const auto marked = codec == 0 ? "gỗ"sv : "go\u0302\u0303"sv;
            CHECK(shown(f.key('g')) == "g");
            CHECK(shown(f.key('o')) == "go");
            f.key('6');
            CHECK(shown(f.key('4')) == marked);
            if (codec) {
                CHECK(shown(f.key(8)) == "go\u0302");
                CHECK(shown(f.key(8)) == "go");
            }
            CHECK(shown(f.key(8)) == "g");
            CHECK(shown(f.key('o')) == "go");
            CHECK(shown(f.key('6')) == (codec == 0 ? "gô"sv : "go\u0302"sv));
            CHECK(shown(f.key('4')) == marked);
            CHECK(committed(f.key(' ')) == std::string(marked) + " ");
            CHECK(!f.key(8).consume);
        }
    }
}

void suggestVowelVariants() {
    Fixture f;
    f.config.suggestions = 1;
    f.config.spell = BRONZECORE_STRICT;
    f.configure();
    const auto hints = [](const TdPlan& plan) {
        return std::string(plan.suggestions, plan.suggestions_len);
    };
    auto choices = hints(f.key('a'));
    for (const auto* word :
         {"á", "à", "ả", "ã", "ạ", "ă", "ắ", "ằ", "ẳ", "ẵ", "ặ", "â", "ấ", "ầ", "ẩ", "ẫ", "ậ"})
        CHECK(choices.find(std::string(word) + "\n") != std::string::npos);
    CHECK(std::count(choices.begin(), choices.end(), '\n') == 71);
    CHECK(shown(f.key('s')) == "á");
    choices = hints(f.key(8));
    CHECK(choices.find("ậ\n") != std::string::npos);
    const auto index = std::count(choices.begin(), choices.begin() + choices.find("ậ\n"), '\n');
    CHECK(committed(f.key(TD_SUGGEST_1 + index)) == "ậ");

    td_context_reset(f.context.get());
    f.key('b');
    f.key('a');
    choices = hints(f.key('c'));
    for (const auto* word : {"bác", "bạc", "bắc", "bặc", "bấc", "bậc"})
        CHECK(choices.find(std::string(word) + "\n") != std::string::npos);
    CHECK(choices.find("bàc\n") == std::string::npos);
    CHECK(choices.find("bâc\n") == std::string::npos);

    td_context_reset(f.context.get());
    f.key('b');
    choices = hints(f.key('n'));
    CHECK(choices.find("bạn\n") != std::string::npos);
    CHECK(choices.find("bến\n") != std::string::npos);
    CHECK(choices.find("bún\n") != std::string::npos);
    td_context_reset(f.context.get());
    f.key('b');
    f.key('a');
    choices = hints(f.key('n'));
    CHECK(choices.find("bạn\n") != std::string::npos);
    CHECK(choices.find("bến\n") != std::string::npos);
    CHECK(choices.find("bún\n") != std::string::npos);

    td_context_reset(f.context.get());
    choices = hints(f.key('o'));
    for (const auto* word : {"ô", "ơ", "ổ", "ỡ", "ợ"})
        CHECK(choices.find(std::string(word) + "\n") != std::string::npos);
    td_context_reset(f.context.get());
    choices = hints(f.key('U'));
    CHECK(choices.find("Ữ\n") != std::string::npos);
    CHECK(choices.find("ữ\n") == std::string::npos);
    td_context_reset(f.context.get());
    f.key('h');
    f.key('u');
    choices = hints(f.key('m'));
    CHECK(choices.find("hừm\n") != std::string::npos);
    CHECK(choices.find("hưm\n") == std::string::npos);
    CHECK(choices.find("hứm\n") == std::string::npos);
}

void appTypingOptions() {
    Fixture f;
    f.config.spell = BRONZECORE_RELAXED;
    f.config.restore = BRONZECORE_RESTORE_OFF;
    f.config.macros_auto = 1;
    f.config.lexicon = bytes("accept|tiếng\nmacro|dc|địa chỉ\n");
    f.config.app_profiles = bytes("app_id,suggestions,restore,macros_auto\n"
                                  "editor,On,OnCommit,Off\n"
                                  "terminal,Off,Immediate,Off\n");
    f.configure();
    const auto key = [&](uint32_t k, std::string_view app) {
        return f.key(k, {}, 0, 0, TD_FOCUS | TD_PREEDIT, 0, app);
    };
    const auto word = [&](std::string_view keys, std::string_view app) {
        TdPlan result{};
        for (const auto ch : keys)
            result = key(static_cast<uint32_t>(ch), app);
        return result;
    };
    const auto hint = key('t', "editor");
    CHECK(std::string_view(hint.suggestions, hint.suggestions_len).find("tiếng") !=
          std::string_view::npos);
    CHECK(key('t', "terminal").suggestions_len == 0);
    CHECK(key('t', "chat").suggestions_len == 0);
    CHECK(shown(word("asq", "editor")) == "áq");
    CHECK(committed(key(' ', "editor")) == "asq ");
    CHECK(shown(word("asq", "terminal")) == "asq");
    CHECK(committed(key(' ', "terminal")) == "asq ");
    CHECK(shown(word("asq", "chat")) == "áq");
    CHECK(committed(key(' ', "chat")) == "áq ");
    for (const bool segmented : {false, true}) {
        f.config.auto_segment = segmented;
        f.configure();
        CHECK(committed(word("dc ", "editor")) == "dc ");
        CHECK(committed(word("dc ", "chat")) == "địa chỉ ");
        word("dc", "editor");
        CHECK(committed(key(TD_MACRO, "editor")) == "địa chỉ");
    }
    const auto profiles = td::readAppProfiles("restore,app_id,macros_auto,suggestions\n"
                                              "Immediate,tool,Off,On\n");
    CHECK(profiles.at("tool").restore == 2);
    CHECK(profiles.at("tool").macrosAuto == 0);
    CHECK(profiles.at("tool").suggestions == 1);
    CHECK(td::readAppProfiles(td::writeAppProfiles(profiles)) == profiles);
}

void appProfileCsv() {
    constexpr auto document = "app_id,mode,encoding\r\n"
                              "editor,Surrounding,Unicode NFD\r\n"
                              "\"tool,\"\"special\"\"\",,VIQR\r\n"
                              "ignored,,\r\n"sv;
    auto profiles = td::readAppProfiles(document);
    CHECK(profiles.size() == 2);
    CHECK(profiles.at("editor").mode == 1 && profiles.at("editor").encoding == 3);
    CHECK(profiles.at("tool,\"special\"").encoding == 4);
    CHECK(td::readAppProfiles(td::writeAppProfiles(profiles)) == profiles);
#if TD_WITH_EBPF
    const auto withFallback =
        td::readAppProfiles("app_id,mode,encoding,fallback\na,,,Surrounding\n");
    CHECK(withFallback.at("a").fallback == 2);
    CHECK(td::readAppProfiles(td::writeAppProfiles(withFallback)) == withFallback);
    const auto withKeymap =
        td::readAppProfiles("app_id,mode,encoding,fallback,keymap\na,,,,Auto\nb,,,,Extended\n");
    CHECK(withKeymap.at("a").keymap == 0 && withKeymap.at("b").keymap == 1);
    CHECK(td::readAppProfiles(td::writeAppProfiles(withKeymap)) == withKeymap);
    const auto withErase =
        td::readAppProfiles("app_id,mode,encoding,fallback,keymap,erase\na,,,,,Scalar\n");
    CHECK(withErase.at("a").erase == 0);
    CHECK(td::readAppProfiles(td::writeAppProfiles(withErase)) == withErase);
#endif
    const auto reordered = td::readAppProfiles(
        "\xef\xbb\xbf\"encoding\",note, app_id ,erase,mode,extra,keymap,fallback\r\n"
        "Unicode NFD,\"future, data\",editor,Scalar,Surrounding,ignored,Extended,Passthrough\r\n"
        "VIQR,ignored,short\r\n");
    CHECK(reordered.size() == 2);
    const auto& editor = reordered.at("editor");
#if TD_WITH_EBPF
    CHECK(editor.mode == 1 && editor.encoding == 3 && editor.erase == 0);
    CHECK(editor.fallback == 0 && editor.keymap == 1);
#else
    CHECK(editor.mode == 1 && editor.encoding == 3);
    const auto unsupported =
        td::readAppProfiles("mode,extra,app_id,encoding\neBPF,some-other-value,editor,VIQR\n");
    CHECK(!unsupported.at("editor").mode && unsupported.at("editor").encoding == 4);
#if TD_WITH_UINPUT
    CHECK(td::writeAppProfiles(unsupported) == "app_id,mode,encoding,fallback\neditor,,VIQR,\n");
#else
    CHECK(td::writeAppProfiles(unsupported) == "app_id,mode,encoding\neditor,,VIQR\n");
#endif
    CHECK(td::readAppProfiles("app_id,mode,encoding\na,Preedit,bad\n").at("a").mode == 0);
#endif
    CHECK(reordered.at("short").encoding == 4 && !reordered.at("short").mode);
    CHECK(td::readAppProfiles(td::writeAppProfiles(reordered)) == reordered);
    CHECK(td::readAppProfiles("app_id\neditor\n").empty());
    CHECK(td::readAppProfiles("note,app_id,mode\nhello,editor,Surrounding\n").at("editor").mode ==
          1);
    td::updateAppProfile(profiles, "editor", false, {});
    CHECK(!profiles.at("editor").mode && profiles.at("editor").encoding == 3);
    td::updateAppProfile(profiles, "editor", true, {});
    CHECK(!profiles.contains("editor"));
    td::updateAppProfile(profiles, "editor", false, 0);
    CHECK(profiles.at("editor").mode == 0 && profiles.at("tool,\"special\"").encoding == 4);
    for (auto invalid :
         {"bad,header\n", "mode,app_id\nSurrounding\n", "app_id,app_id\na,b\n",
          "app_id,mode,mode\na,Preedit,Surrounding\n", "app_id,note\na,\"bad\"quote\n",
#if TD_WITH_EBPF
          "app_id,mode,encoding\na,,Unicode,\n", "app_id,mode,encoding\na,Surrounding,bad\n",
#else
          "app_id,mode,encoding\na,,Unicode,\n",
#endif
          "app_id,mode,encoding\na,,Unicode\na,Preedit,\n",
          "app_id,mode,encoding\n\"a,Preedit,\n"}) {
        bool rejected = false;
        try {
            (void)td::readAppProfiles(invalid);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        CHECK(rejected);
    }
}

#if TD_WITH_EBPF
void ebpfLiteralBoundaries() {
    Fixture f;
    f.config.mode = 2;
    f.config.lexicon = bytes("macro|xy|Xin chào\n");
    for (const bool segmented : {false, true}) {
        f.config.auto_segment = segmented;
        f.configure();
        td_context_reset(f.context.get());
        for (const auto key : ":))"sv) {
            const auto p = f.key(key, {}, 0, 0, TD_FOCUS);
            CHECK(!p.consume && !p.erase && committed(p).empty());
        }

        CHECK(committed(f.key('a', {}, 0, 0, TD_FOCUS)) == "a");
        const auto tone = f.key('s', {}, 0, 0, TD_FOCUS);
        CHECK(tone.consume && tone.erase == 1 && committed(tone) == "á");
        const auto boundary = f.key(')', {}, 0, 0, TD_FOCUS);
        CHECK(!boundary.consume && !boundary.erase && committed(boundary).empty());

        CHECK(f.key('x', {}, 0, 0, TD_FOCUS).consume);
        CHECK(f.key('y', {}, 0, 0, TD_FOCUS).consume);
        const auto macro = f.key(' ', {}, 0, 0, TD_FOCUS);
        CHECK(macro.consume && macro.erase && committed(macro) == "Xin chào ");
    }
}
void fallbackReplayDoubledKeys() {
    // A direct-lane plan rejected before send is replayed through the
    // fallback lane. The replay must step the key once from the pre-plan
    // context: feeding it twice reads as repeat-to-undo (oo/dd/aa stay
    // literal), and clearing the direct context loses the syllable's
    // first key.
    // Configured fallback stays Preedit (the Fixture default): the replay
    // must still reconcile through Surrounding when the snapshot verifies
    // the already-injected first key, or oo/dd/aa restart and stay literal.
    for (const auto& [first, doubled] : {std::pair{"o"sv, "ô"sv}, {"d"sv, "đ"sv}, {"a"sv, "â"sv}}) {
        Fixture f;
        f.config.mode = 2;
        f.configure();
        const char key = first[0];
        // First key lands through eBPF; the app text now holds it.
        CHECK(committed(f.key(key, {}, 0, 0, TD_FOCUS)) == first);
        std::unique_ptr<TdContext, decltype(&td_context_free)> checkpoint{
            td_context_clone(f.context.get()), td_context_free};
        CHECK(checkpoint);
        const auto planned = f.key(key, {}, 0, 0, TD_FOCUS);
        CHECK(planned.from_ebpf && planned.erase == 1 && committed(planned) == doubled);
        // Fallback replay: restore, then step once with the replay flags.
        td_context_restore(f.context.get(), checkpoint.get());
        const auto replay = f.key(key, first, 1, 1,
                                  TD_FOCUS | TD_SURROUNDING | TD_DAEMON_UNAVAILABLE |
                                      TD_FALLBACK_REPLAY,
                                  1);
        CHECK(replay.consume && !replay.from_ebpf && replay.surrounding_edit);
        CHECK(replay.erase == 1 && committed(replay) == doubled);
    }
    // Preedit fallback, daemon rejects every key before send: the first key
    // replays into Preedit, later keys plan there directly.
    {
        Fixture f;
        f.config.mode = 2;
        f.configure();
        std::unique_ptr<TdContext, decltype(&td_context_free)> checkpoint{
            td_context_clone(f.context.get()), td_context_free};
        CHECK(checkpoint);
        CHECK(committed(f.key('o', {}, 0, 0, TD_FOCUS)) == "o");
        td_context_restore(f.context.get(), checkpoint.get());
        const auto replay = f.key('o', {}, 0, 0,
                                  TD_FOCUS | TD_PREEDIT | TD_DAEMON_UNAVAILABLE | TD_FALLBACK_REPLAY);
        CHECK(!replay.from_ebpf && shown(replay) == "o");
        CHECK(shown(f.key('o', {}, 0, 0, TD_FOCUS | TD_PREEDIT | TD_DAEMON_UNAVAILABLE)) == "ô");
        CHECK(committed(f.key(' ', {}, 0, 0, TD_FOCUS | TD_PREEDIT | TD_DAEMON_UNAVAILABLE)) ==
              "ô ");
    }
}
void daemonStartupPolicy() {
    Fixture f;
    f.config.app_profiles = bytes("app_id,mode,encoding,fallback,keymap\n"
                                  "future-app,eBPF,,,\neditor,Preedit,,,Auto\n");
    f.configure();
    CHECK(td::ebpfConfigured(*f.engine));

    const TdFrame future{bytes("future-app"), {}, 0, 0, TD_FOCUS};
    CHECK(td_choose_mode(f.engine.get(), f.context.get(), &future, TD_MODE_INHERIT));
    CHECK(!td::ebpfConfigured(*f.engine));

    f.config.mode = 2;
    f.config.app_profiles = {};
    f.configure();
    CHECK(td::ebpfConfigured(*f.engine));
}
#endif

#if TD_WITH_UINPUT
void uinputVniToneAfterVowelShape() {
    Fixture f;
    f.config.mode = TD_MODE_UINPUT;
    f.config.map = 1;
    f.config.spell = BRONZECORE_RELAXED;
    f.config.restore = BRONZECORE_IMMEDIATE;
    f.configure();

    std::string output;
    for (const unsigned char k : "tieng61 vie6t5"sv) {
        const auto plan = f.key(k, {}, 0, 0, TD_FOCUS);
        CHECK(plan.from_uinput);
        for (uint32_t erase = 0; erase < plan.erase; ++erase) {
            CHECK(!output.empty());
            do {
                const auto tail = static_cast<unsigned char>(output.back());
                output.pop_back();
                if ((tail & 0xC0) != 0x80)
                    break;
            } while (!output.empty());
        }
        output.append(committed(plan));
        if (!plan.consume)
            output.push_back(static_cast<char>(k));
    }
    CHECK(output == "tiếng việt");
}
#endif

void codecInventories() {
    const auto validScalar = [](uint32_t cp) {
        return !(cp < 0x20U && !(cp >= 9U && cp <= 13U)) && cp != 0x7FU;
    };
    for (uint8_t id = 0; id < TD_CODEC_COUNT; ++id) {
        const auto codec = static_cast<td::Codec>(id);
        const auto inventory = td::codecInventory(codec);
        const auto* raw = td_codec_inventory(id);
        CHECK(raw != nullptr);
        CHECK(inventory.size() == raw->count);
        CHECK(!inventory.empty() && inventory.size() <= TD_CODEC_INVENTORY_MAX);
        CHECK(std::ranges::is_sorted(inventory));
        CHECK(std::adjacent_find(inventory.begin(), inventory.end()) == inventory.end());
        for (size_t i = 0; i < inventory.size(); ++i)
            CHECK(td::codecInventoryIndex(codec, inventory[i]) == static_cast<int>(i));
        CHECK(td::codecInventoryIndex(codec, 0x10FFFFU) == -1);

        if (codec == td::Codec::Unicode || codec == td::Codec::UnicodeNfd) {
            CHECK(inventory.size() == TD_EBPF_UNICODE_COUNT);
            CHECK(td::codecInventoryIndex(codec, 0x1EA5U) >= 0);
            CHECK(td::codecInventoryIndex(codec, 0x0301U) >= 0);
            continue;
        }
        if (codec == td::Codec::Viqr || codec == td::Codec::NcrDecimal ||
            codec == td::Codec::NcrHex || codec == td::Codec::CUnicode ||
            codec == td::Codec::CUtf8Octal) {
            CHECK(inventory.size() == 95U);
            CHECK(inventory.front() == 0x20U && inventory.back() == 0x7EU);
            CHECK(td::codecInventoryIndex(codec, 0x00E1U) == -1);
            continue;
        }
        // Font codecs: the inventory must be exactly the byte-to-codepoint
        // mapping of appendEncoded() over every glyph BronzeCore can emit.
        std::set<uint32_t> expected;
        for (uint32_t cp = 0x20U; cp <= 0x7EU; ++cp)
            expected.insert(cp);
        // projectCodec() passes valid western codepoints through directly for
        // font codecs; they are also the 0x80-0x9F byte mapping.
        for (uint32_t byte = 0x80U; byte <= 0x9FU; ++byte) {
            const auto mapped = td::codecByteCodepoint(static_cast<unsigned char>(byte));
            if (validScalar(mapped))
                expected.insert(mapped);
        }
        for (const uint32_t cp : td_ebpf_unicode_codepoints) {
            if (cp < 0x80U || (cp >= 0x300U && cp <= 0x36FU))
                continue;
            char utf8[4]{};
            size_t length = 0;
            if (cp < 0x800U) {
                utf8[0] = static_cast<char>(0xC0U | (cp >> 6));
                utf8[1] = static_cast<char>(0x80U | (cp & 0x3FU));
                length = 2;
            } else {
                utf8[0] = static_cast<char>(0xE0U | (cp >> 12));
                utf8[1] = static_cast<char>(0x80U | ((cp >> 6) & 0x3FU));
                utf8[2] = static_cast<char>(0x80U | (cp & 0x3FU));
                length = 3;
            }
            BronzeCore state{};
            if (!bronzecore_import(&state, 0, utf8))
                continue;
            std::array<char, 64 * BRONZECORE_ENCODE_GLYPH_CAPACITY> out{};
            const auto result =
                bronzecore_render(&state, 0, td::codecEncoder(codec), out.data(), out.size());
            if (result.status != BRONZECORE_OUTPUT_OK)
                continue;
            for (size_t i = 0; i < result.bytes; ++i) {
                const auto mapped = td::codecByteCodepoint(static_cast<unsigned char>(out[i]));
                if (validScalar(mapped))
                    expected.insert(mapped);
            }
            (void)length;
        }
        CHECK(inventory.size() == expected.size());
        for (const auto cp : expected)
            CHECK(td::codecInventoryIndex(codec, cp) >= 0);
        CHECK(td::codecInventoryIndex(codec, 0x1EA5U) == -1);
    }
    CHECK(td::codecByteCodepoint(0xB5U) == 0x00B5U);
    CHECK(td::codecByteCodepoint(0x80U) == 0x20ACU);
    CHECK(td::codecByteCodepoint(0x81U) == 0U);
}

void perAppCodecSelection() {
    Fixture f;
    f.config.mode = 2;
    f.config.codec = 0;
    f.config.app_profiles = bytes("app_id,mode,encoding\n"
                                  "appA,,TCVN3\n"
                                  "appB,,VNI Windows\n");
    f.configure();
    const TdFrame frameA{bytes("appA"), {}, 0, 0, TD_FOCUS};
    const TdFrame frameB{bytes("appB"), {}, 0, 0, TD_FOCUS};
    const TdFrame frameOther{bytes("other"), {}, 0, 0, TD_FOCUS};
    CHECK(td_codec(f.engine.get(), &frameA) == TD_CODEC_TCVN3);
    CHECK(td_codec(f.engine.get(), &frameB) == TD_CODEC_VNI_WINDOWS);
    CHECK(td_codec(f.engine.get(), &frameOther) == TD_CODEC_UNICODE);
    CHECK(committed(f.key('a', {}, 0, 0, TD_FOCUS, 0, "appA")) == "a");
    CHECK(committed(f.key('s', {}, 0, 0, TD_FOCUS, 0, "appA")) == "\xC2\xB8");
    CHECK(committed(f.key('a', {}, 0, 0, TD_FOCUS, 0, "appB")) == "a");
    CHECK(committed(f.key('s', {}, 0, 0, TD_FOCUS, 0, "appB")) == "\xC3\xB9");
    // Changing the profile changes the codec used by the same app.
    f.config.app_profiles = bytes("app_id,mode,encoding\n"
                                  "appA,,VISCII\n"
                                  "appB,,VNI Windows\n");
    f.configure();
    CHECK(td_codec(f.engine.get(), &frameA) == TD_CODEC_VISCII);
    CHECK(committed(f.key('a', {}, 0, 0, TD_FOCUS, 0, "appA")) == "a");
    CHECK(committed(f.key('s', {}, 0, 0, TD_FOCUS, 0, "appA")) == "\xC3\xA1");
    CHECK(td_choose_codec(f.engine.get(), &frameA, TD_CODEC_TCVN3));
    CHECK(td_codec(f.engine.get(), &frameA) == TD_CODEC_TCVN3);
    CHECK(td_choose_codec(f.engine.get(), &frameA, static_cast<uint8_t>(td::codecNames.size())));
    CHECK(td_codec(f.engine.get(), &frameA) == TD_CODEC_UNICODE);
}

void modesAndNormalization() {
    Fixture f;
    f.config.nfd = 1;
    f.configure();
    CHECK(f.feed("aas ") == "a\u0302\u0301 "sv);
    f.config.nfd = 0;
    f.configure();
    const auto p = f.key('a');
    CHECK(shown(p) == "a");
    const TdFrame frame{bytes("editor"), {}, 0, 0, TD_FOCUS | TD_PREEDIT | TD_SURROUNDING};
    CHECK(td_choose_mode(f.engine.get(), f.context.get(), &frame, 1));
    CHECK(td_mode(f.engine.get(), f.context.get(), &frame) == 1);
    CHECK(td_lane(f.engine.get(), f.context.get(), &frame) == 0);
    CHECK(f.feed("s ") == "á ");
    CHECK(td_lane(f.engine.get(), f.context.get(), &frame) == 1);
}
} // namespace
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--cold-start") {
        coldSurroundingStart();
        return 0;
    }
    preeditOrder();
    mixedTelex();
    settlePreedit();
    passthroughEchoGate();
    escapedRestoreBaseline();
    singleLettersAndPrefixes();
    telexPresets();
    mixedKeymaps();
    restoreEscape();
    ownedSuffixOnly();
    delayedAndroidSurrounding();
    surroundingMissingEcho();
    surroundingContextSync();
    parsingAndMacros();
    codecs();
    codecInventories();
    perAppCodecSelection();
    modesAndNormalization();
#if TD_WITH_UINPUT
    uinputVniToneAfterVowelShape();
#endif
    appProfileCsv();
    appTypingOptions();
    suggestVowelVariants();
#if TD_WITH_EBPF
    daemonStartupPolicy();
    ebpfLiteralBoundaries();
    fallbackReplayDoubledKeys();
#endif
    strictModesAndNfdEdits();
    inlineCompletion();
    reopenSurroundingWord();
    normalizedSurrounding();
#if TD_WITH_EBPF
    perAppEraseUnit();
#endif
    minimalNfdSuffixEdit();
    outputBackspace();
}
