/*
 * SPDX-FileCopyrightText: 2026 Kazoku <k4zoku@disr.it>
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "fcitx/context.hpp"
#if TD_WITH_UINPUT
#include "fcitx/input_layout.hpp"
#endif
#include "android/editors.hpp"
#if TD_WITH_EBPF
#include "linux-preflight.hpp"
#include "ebpf/ipc-bootstrap.hpp"
#include "ebpf/shm.h"
#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include <chrono>
#include <climits>
#include <thread>
// Loads the same module and exercises Fcitx Core's real InputContext API.
// This recording frontend stands in for a display server or application.
#include <fcitx/action.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcitx/inputmethodmanager.h>
#include <fcitx/menu.h>
#include <fcitx/statusarea.h>
#include <fcitx/userinterfacemanager.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-utils/utf8.h>
#include <fcitx-utils/event.h>
#include <dlfcn.h>
#include <utf8proc.h>
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>
using namespace fcitx;

#define CHECK(x) do { if (!(x)) { std::cerr<<"line "<<__LINE__<<": "<<#x<<"\n"; std::exit(1); } } while (0)
class Client final : public InputContextV2 {
public:
    Client(Instance &i, bool sur=true,std::string app="test", const char* frontend="headless-trongdong")
        : InputContextV2(i.inputContextManager(),app), frontend_(frontend) {
        created();
        setCapabilityFlags(sur ? CapabilityFlags{CapabilityFlag::Preedit}|CapabilityFlag::SurroundingText : CapabilityFlags{CapabilityFlag::Preedit});
        setEnablePreedit(true);
        setText("",0,0);
    }
    ~Client() override { destroy(); }
    const char *frontend() const override { return frontend_; }
    void setText(std::string s,unsigned cursor,unsigned anchor) {
        text=std::move(s); cursor_=cursor; anchor_=anchor; publish();
    }
    void publish() {
        surroundingText().setText(text,cursor_,anchor_);
        updateSurroundingText();
    }
    std::string preedit() const { return inputPanel().clientPreedit().toString(); }
    void simulate(std::string_view s) { commitStringImpl(std::string(s)); }
    void commitStringImpl(const std::string &s) override {
        if (ignoreEmptyCommit && s.empty())
            return;
        commitAt(s, utf8::length(s));
    }
    void commitStringWithCursorImpl(const std::string &s, size_t cursor) override {
        commitAt(s, cursor);
    }
    unsigned cursor() const { return cursor_; }
    void commitAt(const std::string &s, size_t offset) {
        const auto a=std::min(cursor_,anchor_), b=std::max(cursor_,anchor_);
        text.replace(byte(a),byte(b)-byte(a),s);
        cursor_=anchor_=a+static_cast<unsigned>(offset);
        if (normalizeNfc) {
            const auto split = byte(cursor_);
            const auto nfc = [](std::string value) {
                const auto ptr = reinterpret_cast<const uint8_t*>(value.c_str());
                std::unique_ptr<uint8_t, decltype(&std::free)> out(utf8proc_NFC(ptr), std::free);
                CHECK(out);
                return std::string(reinterpret_cast<const char*>(out.get()));
            };
            const auto left = nfc(text.substr(0, split));
            text = left + nfc(text.substr(split));
            cursor_ = anchor_ = static_cast<unsigned>(utf8::length(left));
        }
        ++commits;
        if (!stale) { publish(); }
    }
    void deleteSurroundingTextImpl(int offset,unsigned size) override {
        CHECK(offset <= 0 && static_cast<unsigned>(-offset) <= cursor_);
        const unsigned start = cursor_ + offset;
        CHECK(start + size <= utf8::length(text));
        text.erase(byte(start), byte(start + size) - byte(start));
        cursor_=anchor_=start;
        ++deletes;
        if (!stale) { publish(); }
    }
    void forwardKeyImpl(const ForwardKeyEvent& e) override {
        forwarded.push_back({e.rawKey(), e.time()});
    }
    std::vector<std::pair<Key, int>> forwarded;
    void updatePreeditImpl() override {}
    std::string text;
    bool stale=false,normalizeNfc=false,ignoreEmptyCommit=false;
    unsigned deletes=0, commits=0;
private:
    size_t byte(unsigned n) const {
        if (n==0) { return 0; }
        CHECK(n <= utf8::length(text));
        return static_cast<size_t>(utf8::ncharByteLength(text.begin(),n));
    }
    unsigned cursor_=0, anchor_=0;
    const char* frontend_;
};

template <typename T>
constexpr bool hasCustomModePopup = requires(T& instance, InputContext* context, const std::string& message) {
    instance.showCustomInputMethodInformation(context, message);
};

template <typename Panel> std::string modePopup(const Panel& panel) {
    if constexpr (requires { panel.overlayMessage(); })
        return panel.overlayMessage().toString();
    else
        return panel.auxUp().toString();
}
struct Run {
    InputMethodEngine &engine;
    InputMethodEntry entry{"trongdong","Trống Đồng","vi","trongdong"};
    void focus(Client &c) {
        c.focusIn();
        InputContextEvent e(&c,EventType::InputContextFocusIn);
        engine.activate(entry,e);
    }
    void unfocus(Client &c) {
        InputContextEvent e(&c,EventType::InputContextFocusOut);
        engine.deactivate(entry,e); c.focusOut();
    }
    bool key(Client &c,KeySym k,bool release=false,KeyStates states=KeyStates{}) {
        KeyEvent e(&c,Key(k,states),release);
        engine.keyEvent(entry,e);
        return e.accepted();
    }
    void textKeys(Client &c,std::string_view s) { for (auto k:s) { CHECK(key(c,static_cast<KeySym>(k))); } }
    void customMap(std::initializer_list<std::pair<const char*, const char*>> bindings) {
        RawConfig rules;
        rules.get("Bindings", true);
        unsigned index = 0;
        for (const auto& [key, action] : bindings) {
            const auto path = "Bindings/" + std::to_string(index++);
            rules.setValueByPath(path + "/Key", key);
            rules.setValueByPath(path + "/Action", action);
        }
        engine.setSubConfig("custom-keymap", rules);
    }
    void settings(std::initializer_list<std::pair<const char *,const char *>> options) {
        RawConfig conf, profiles;
        for (const auto& [path, value] : options) {
            auto& target = std::string_view(path).starts_with("AppProfiles/") ? profiles : conf;
            target.setValueByPath(path, value);
        }
        engine.setConfig(conf);
        if (profiles.get("AppProfiles"))
            engine.setSubConfig("app-profiles", profiles);
    }
};
#if TD_WITH_EBPF
static int fallbackDaemon() {
    using namespace std::chrono_literals;
    constexpr int socket = td::ipc::childSocket;
    td::ipc::Fd fd(td::ipc::createRegion(sizeof(td_ebpf_shm_region)));
    CHECK(fd.get() >= 0);
    auto* region = static_cast<td_ebpf_shm_region*>(
        mmap(nullptr, sizeof(td_ebpf_shm_region), PROT_READ | PROT_WRITE, MAP_SHARED, fd.get(), 0));
    CHECK(region != MAP_FAILED);
    region->control.magic = TD_EBPF_SHM_MAGIC;
    region->control.version = TD_EBPF_SHM_VERSION;
    region->control.size = sizeof(*region);
    region->control.daemon_pid = getpid();
    region->control.addon_pid = getppid();
    region->control.generation = 1;
    region->control.focus_generation = 1;
    if (std::getenv("TD_TEST_SLOTS_BUSY")) {
        for (auto& slot : region->slots)
            slot.state = TD_EBPF_SLOT_CLAIMED;
    }
    __atomic_store_n(&region->control.ready, 1U, __ATOMIC_RELEASE);
    CHECK(td::ipc::sendRegion(socket, fd.get()));
    unsigned requests = 0;
    const bool ambiguous = std::getenv("TD_TEST_AMBIGUOUS") != nullptr;
    while (!td::ipc::peerDisconnected(socket) &&
           !__atomic_load_n(&region->control.shutdown_requested, __ATOMIC_ACQUIRE)) {
        for (auto& slot : region->slots) {
            if (__atomic_load_n(&slot.state, __ATOMIC_ACQUIRE) != TD_EBPF_SLOT_PENDING)
                continue;
            ++requests;
            CHECK(requests <= (ambiguous ? 1U : 2U));
            if (!ambiguous && requests == 1) {
                slot.result = 0;
            } else {
                slot.result = ambiguous ? -EINPROGRESS : -EAGAIN;
            }
            __atomic_store_n(&slot.state, slot.result == 0 ? TD_EBPF_SLOT_DONE : TD_EBPF_SLOT_FAILED,
                             __ATOMIC_RELEASE);
            __atomic_add_fetch(&region->control.wake, 1U, __ATOMIC_RELEASE);
            (void)syscall(SYS_futex, &region->control.wake, FUTEX_WAKE, INT_MAX, nullptr, nullptr, 0);
        }
        std::this_thread::sleep_for(1ms);
    }
    munmap(region, sizeof(td_ebpf_shm_region));
    return 0;
}

static int checkFallback(Instance& instance, Run& r, bool ambiguous, bool busy, bool shift) {
    using namespace std::chrono_literals;
    Client client(instance, false, "fallback-ipc", "wayland_v2");
    r.settings({{"Output/Mode", "eBPF"}, {"Ebpf/DefaultFallback", busy ? "Preedit" : "Passthrough"}});
    r.focus(client);
    auto* mode = instance.userInterfaceManager().lookupAction("trongdong-mode");
    auto* state = client.propertyAs<td::frontend::Context>("trongdong_context");
    CHECK(mode && state);
    bool sent = false;
    const auto start = std::chrono::steady_clock::now();
    const Key first(FcitxKey_b, KeyStates{}, 56);
    const Key second(FcitxKey_C, KeyState::Shift, 54);
    const Key third(FcitxKey_d, KeyStates{}, 40);
    const auto key = [&](const Key& k, int time) {
        KeyEvent e(&client, k, false, time);
        r.engine.keyEvent(r.entry, e);
        CHECK(e.accepted());
    };
    auto timer = instance.eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + 1000, 1000,
        [&](EventSourceTime* timer, uint64_t) {
            CHECK(std::chrono::steady_clock::now() - start < 4s);
            if (!sent && mode->shortText(&client) == "Mode: eBPF") {
                if (shift) {
                    CHECK(!r.key(client, FcitxKey_Shift_L));
                    CHECK(!r.key(client, FcitxKey_colon, false, KeyState::Shift));
                    for (int i = 0; i < 3; ++i)
                        CHECK(!r.key(client, FcitxKey_parenright, false, KeyState::Shift));
                    CHECK(!r.key(client, FcitxKey_Shift_L, true));
                    CHECK(state->ebpfRequestId == 0 && state->heldKeys.empty());
                    CHECK(client.text.empty() && client.forwarded.empty());
                    sent = true;
                    instance.eventLoop().exit();
                    return false;
                }
                if (busy) {
                    key(Key(FcitxKey_a), 20);
                    key(Key(FcitxKey_s), 21);
                    CHECK(client.preedit() == "á" && client.forwarded.empty());
                    CHECK(state->ebpfRequestId == 0 && state->heldKeys.empty());
                    sent = true;
                    instance.eventLoop().exit();
                    return false;
                }
                key(first, 20);
                CHECK(state->ebpfRequestId != 0);
                key(second, 21);
                key(third, 22);
                CHECK(state->heldKeys.size() == 2);
                sent = true;
            }
            if (sent && state->ebpfRequestId == 0 && state->heldKeys.empty()) {
                CHECK(client.forwarded.size() == 2);
                CHECK(client.forwarded[0].first == second && client.forwarded[0].second == 21);
                CHECK(client.forwarded[1].first == third && client.forwarded[1].second == 22);
                CHECK(client.text.empty());
                instance.eventLoop().exit();
                return false;
            }
            timer->setTime(fcitx::now(CLOCK_MONOTONIC) + 5000);
            timer->setOneShot();
            return true;
        });
    instance.eventLoop().exec();
    CHECK(sent);
    r.unfocus(client);
    std::cout << (shift ? "Shifted punctuation passed through without an edit\n" :
                  busy ? "Full request queue: configured Preedit handled the same key\n" :
                  ambiguous ? "Ambiguous edit: kept queued keys, did not replay the original\n"
                            : "Unstarted queued edit: returned its own original key in order\n");
    return 0;
}

static int checkPrivateEbpf(Instance& instance, Run& r) {
    using namespace std::chrono_literals;
    Client client(instance, false, "private-ebpf", "wayland_v2");
    client.setCapabilityFlags(CapabilityFlags{CapabilityFlag::Password} | CapabilityFlag::Preedit);
    r.settings({{"Output/Mode", "eBPF"}, {"Ebpf/DefaultFallback", "Passthrough"},
                {"Output/AllowPrivateInput", "True"}});
    r.focus(client);
    auto* mode = instance.userInterfaceManager().lookupAction("trongdong-mode");
    auto* state = client.propertyAs<td::frontend::Context>("trongdong_context");
    CHECK(mode && state);
    bool sent = false;
    const auto start = std::chrono::steady_clock::now();
    auto timer = instance.eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + 1000, 1000,
        [&](EventSourceTime* timer, uint64_t) {
            CHECK(std::chrono::steady_clock::now() - start < 4s);
            if (!sent && mode->shortText(&client) == "Mode: eBPF") {
                // Allowed private field: the edit goes to the daemon exactly
                // like any other eBPF field instead of the fallback lane.
                CHECK(r.key(client, FcitxKey_a) && state->ebpfRequestId != 0);
                sent = true;
            }
            if (sent && state->ebpfRequestId == 0) {
                CHECK(client.forwarded.empty());
                instance.eventLoop().exit();
                return false;
            }
            timer->setTime(fcitx::now(CLOCK_MONOTONIC) + 5000);
            timer->setOneShot();
            return true;
        });
    instance.eventLoop().exec();
    CHECK(sent);
    r.unfocus(client);
    // Without the option every key passes straight through to the application.
    r.settings({{"Output/AllowPrivateInput", "False"}});
    r.focus(client);
    CHECK(!r.key(client, FcitxKey_a) && state->ebpfRequestId == 0);
    r.unfocus(client);
    std::cout << "Private field allowed: the eBPF daemon handles the edit\n";
    return 0;
}
#endif

int main(int argc,char **argv) {
#if TD_WITH_EBPF
    if (argc == 2 && std::string_view(argv[1]) == "--ipc-fd=3")
        return fallbackDaemon();
    const bool checkFallbackMode = argc == 3 && std::string_view(argv[2]) == "--check-fallback";
    const bool ambiguous = argc == 3 && std::string_view(argv[2]) == "--check-ambiguous";
    const bool busy = argc == 3 && std::string_view(argv[2]) == "--check-fallback-busy";
    const bool shift = argc == 3 && std::string_view(argv[2]) == "--check-shift-passthrough";
    const bool privateEbpf = argc == 3 && std::string_view(argv[2]) == "--check-private-ebpf";
    if (checkFallbackMode || ambiguous || busy || shift || privateEbpf) {
        if (const int status = td::test::checkMockDaemon(); status != 0)
            return status;
        if (busy)
            CHECK(setenv("TD_TEST_SLOTS_BUSY", "1", 1) == 0);
        else
            CHECK(unsetenv("TD_TEST_SLOTS_BUSY") == 0);
        CHECK(setenv("TRONGDONG_EBPF_DAEMON_PATH", "/proc/self/exe", 1) == 0);
        if (ambiguous)
            CHECK(setenv("TD_TEST_AMBIGUOUS", "1", 1) == 0);
        else
            CHECK(unsetenv("TD_TEST_AMBIGUOUS") == 0);
    }
    CHECK(argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--check-logging") ||
          checkFallbackMode || ambiguous || busy || shift || privateEbpf);
#else
    CHECK(argc == 2 || (argc == 3 && std::string_view(argv[2]) == "--check-logging"));
#endif
    const bool checkLogging = argc == 3 && std::string_view(argv[2]) == "--check-logging";
    const bool discover=std::string_view(argv[1])=="--discover";
    char arg0[]="td-headless", arg1[]="--disable=all", arg2[]="--enable=trongdong,keyboard";
    char verbose[] = "--verbose=trongdong=5";
    char *args[]={arg0,arg1,discover ? arg2 : checkLogging ? verbose : nullptr,nullptr};
    Instance instance(discover || checkLogging ? 3 : 2,args);
    instance.addonManager().registerDefaultLoader(nullptr);
    instance.initialize();
    std::unique_ptr<AddonInstance> direct;
    AddonInstance *addon=nullptr;
    if (discover) {
        const auto* entry = instance.inputMethodManager().entry("trongdong");
        CHECK(entry && entry->name() == "Trống Đồng");
        CHECK(entry->icon() == "fcitx-trongdong" && entry->label().empty());
        addon=instance.addonManager().addon("trongdong",true);
    } else {
        auto *lib=dlopen(argv[1],RTLD_LOCAL|RTLD_NOW);
        if (!lib) { std::cerr << dlerror() << '\n'; return 1; }
        auto factory=reinterpret_cast<AddonFactory*(*)()>(dlsym(lib,"fcitx_addon_factory_instance"));
        CHECK(factory);
        direct.reset(factory()->create(&instance.addonManager()));
        addon=direct.get();
    }
    auto *engine=dynamic_cast<InputMethodEngine*>(addon);
    CHECK(engine);
    Run r{*engine};
#if TD_WITH_EBPF
    if (checkFallbackMode || ambiguous || busy || shift)
        return checkFallback(instance, r, ambiguous, busy, shift);
    if (privateEbpf)
        return checkPrivateEbpf(instance, r);
#endif
    {
        Client firstRun(instance, false, "first-run-mode");
        r.focus(firstRun);
        auto& ui = instance.userInterfaceManager();
#if TD_WITH_EBPF
        CHECK(ui.lookupAction("trongdong-mode-ebpf")->isChecked(&firstRun));
#if TD_WITH_UINPUT
        const auto* next = ui.lookupAction("trongdong-mode-uinput");
#else
        const auto* next = ui.lookupAction("trongdong-mode-preedit");
#endif
#else
        CHECK(ui.lookupAction("trongdong-mode-preedit")->isChecked(&firstRun));
        const auto* next = ui.lookupAction("trongdong-mode-surrounding");
#endif
        CHECK(r.key(firstRun, FcitxKey_grave, false, KeyState::Ctrl));
        CHECK(next && next->isChecked(&firstRun));
        r.unfocus(firstRun);
        r.settings({{"Output/Mode", "Preedit"}});
    }
    {
        const auto passwordCaps = CapabilityFlags{CapabilityFlag::Password} | CapabilityFlag::Preedit;
        const auto privateCaps = CapabilityFlags{CapabilityFlag::Sensitive} | CapabilityFlag::Preedit |
                                 CapabilityFlag::SurroundingText;
        Client password(instance, false, "PRIVATE_PASSWORD_PREEDIT", "androidfrontend");
        password.setCapabilityFlags(passwordCaps);
        r.focus(password);
        CHECK(!r.key(password, FcitxKey_a) && password.preedit().empty());
        r.unfocus(password);
        r.settings({{"Output/Mode", "Preedit"}, {"Lexicon/Suggestions", "True"},
                    {"AppProfiles/0/AppId", "PRIVATE_PASSWORD_PREEDIT"},
                    {"AppProfiles/0/AllowPrivateInput", "On"}});
        r.focus(password);
        r.textKeys(password, "as");
        CHECK(password.preedit() == "á" && password.inputPanel().candidateList());
        CHECK(r.key(password, FcitxKey_space) && password.text == "á ");
        r.unfocus(password);
        engine->reloadConfig();
        r.focus(password);
        r.textKeys(password, "af");
        CHECK(password.preedit() == "à");
        r.unfocus(password);

        Client sensitive(instance, true, "PRIVATE_SURROUNDING_TEXT");
        sensitive.setCapabilityFlags(privateCaps);
        r.settings({{"Output/Mode", "Surrounding"}, {"Output/AllowPrivateInput", "True"},
                    {"AppProfiles/0/AppId", "PRIVATE_PASSWORD_PREEDIT"},
                    {"AppProfiles/0/AllowPrivateInput", "Off"}});
        r.focus(password);
        CHECK(!r.key(password, FcitxKey_a) && password.preedit().empty());
        r.unfocus(password);
        r.focus(sensitive);
        r.textKeys(sensitive, "as");
        CHECK(sensitive.text == "á" && sensitive.deletes == 1 && sensitive.preedit().empty());
        CHECK(sensitive.inputPanel().candidateList());
        r.settings({{"Output/AllowPrivateInput", "False"}});
        CHECK(!r.key(sensitive, FcitxKey_f) && sensitive.text == "á");
        r.unfocus(sensitive);
        r.settings({{"Output/Mode", "Preedit"}, {"Lexicon/Suggestions", "False"}});
    }
    if (discover) {
        const auto* entry = instance.inputMethodManager().entry("trongdong");
        CHECK(entry);
        Client iconClient(instance);
        const auto checkStatusIcon = [&](std::string_view name) {
            const auto icon = engine->subModeIcon(*entry, iconClient);
            const std::string file = "/" + std::string(name) + ".svg";
            if (std::getenv("TD_EXPECT_EXPORTED_ICON"))
                CHECK(icon.starts_with("/") && icon.ends_with(file) && std::ifstream(icon).good());
            else
                CHECK(icon == name || (icon.starts_with("/") && icon.ends_with(file)));
        };
        checkStatusIcon("fcitx-trongdong");
#if !TD_ANDROID_CONFIG
        r.settings({{"Appearance/IconStyle", "Trống Đồng mono"}});
        checkStatusIcon("fcitx-trongdong-mono");
        r.settings({{"Appearance/IconStyle", "V mono"}});
        checkStatusIcon("fcitx-trongdong-v");
        RawConfig iconSchema;
        engine->getConfig()->dumpDescription(iconSchema);
        const auto* tooltip = iconSchema.valueByPath("Appearance$AppearanceSettings/CustomIcon/Tooltip");
        CHECK(tooltip && tooltip->find("~/.local/share/icons/hicolor/scalable/status/") != tooltip->npos &&
              tooltip->find("~/.var/app/org.fcitx.Fcitx5/data/icons/hicolor/scalable/status/") != tooltip->npos);
        r.settings({{"Appearance/IconStyle", "Custom"}});
        checkStatusIcon("fcitx-trongdong"); // Empty name.
        r.settings({{"Appearance/CustomIcon", "my-trongdong"}});
        checkStatusIcon("my-trongdong");
        r.settings({{"Appearance/CustomIcon", "my-second-icon"}});
        checkStatusIcon("my-second-icon");
        r.settings({{"Appearance/CustomIcon", "../my-trongdong.svg"}});
        checkStatusIcon("fcitx-trongdong");
        r.settings({{"Appearance/CustomIcon", "my-trongdong"}});
        checkStatusIcon("my-trongdong");
        r.settings({{"Appearance/IconStyle", "Original"}});
        checkStatusIcon("fcitx-trongdong");
        r.settings({{"Appearance/IconStyle", "Custom"}});
        checkStatusIcon("my-trongdong"); // Name retained across style switches.
        r.settings({{"Appearance/IconStyle", "Original"}, {"Appearance/CustomIcon", ""}});
        checkStatusIcon("fcitx-trongdong");
#endif
        CHECK(engine->subModeLabel(*entry, iconClient).empty());
        auto& manager = instance.inputMethodManager();
        auto originalGroup = manager.currentGroup();
        auto popupGroup = originalGroup;
        popupGroup.inputMethodList().emplace_back("trongdong");
        manager.setGroup(std::move(popupGroup));
        iconClient.focusIn();
        instance.setCurrentInputMethod(&iconClient, "trongdong", true);
        instance.showInputMethodInformation(&iconClient);
        CHECK(modePopup(iconClient.inputPanel()) == "Trống Đồng (Simple Telex)");
        r.settings({{"Typing/InputMethod", "VNI"}});
        instance.showInputMethodInformation(&iconClient);
        CHECK(modePopup(iconClient.inputPanel()) == "Trống Đồng (VNI)");
        r.settings({{"Typing/InputMethod", "Simple Telex"}});
        r.textKeys(iconClient, "tieengs");
        CHECK(iconClient.text.empty() && iconClient.preedit() == "tiếng");
        iconClient.focusOut();
        CHECK(iconClient.text == "tiếng" && iconClient.commits == 1 && iconClient.preedit().empty());

        Client frontendCommit(instance, false, "frontend-unfocus-commit");
        frontendCommit.setCapabilityFlags(CapabilityFlags{CapabilityFlag::Preedit} |
                                           CapabilityFlag::ClientUnfocusCommit);
        frontendCommit.focusIn();
        instance.setCurrentInputMethod(&frontendCommit, "trongdong", true);
        r.textKeys(frontendCommit, "tieengs");
        CHECK(frontendCommit.preedit() == "tiếng");
        frontendCommit.simulate(frontendCommit.preedit());
        frontendCommit.focusOut();
        CHECK(frontendCommit.text == "tiếng" && frontendCommit.commits == 1);

        Client resetClient(instance, false, "cancelled-preedit");
        resetClient.focusIn();
        instance.setCurrentInputMethod(&resetClient, "trongdong", true);
        r.textKeys(resetClient, "tieengs");
        CHECK(resetClient.preedit() == "tiếng");
        resetClient.reset();
        CHECK(resetClient.preedit().empty() && resetClient.text.empty());
        resetClient.focusOut();
        CHECK(resetClient.commits == 0);
        manager.setGroup(std::move(originalGroup));
    }
    if (checkLogging) {
#if TD_ANDROID_CONFIG
        RawConfig invalid;
        invalid.setValueByPath("AndroidEditors/Rules/0/Kind", "bad-rule");
        invalid.setValueByPath("AndroidEditors/Rules/0/Word", "BAD_RULE_PAYLOAD");
        engine->setConfig(invalid);
#else
        r.customMap({{"BAD_RULE_PAYLOAD", "Acute"}});
#endif
        Client redacted(instance, false, "logging-test");
        redacted.setText("PRIVATE_SURROUNDING_PAYLOAD", 0, 0);
        r.settings({{"Output/Mode", "Preedit"}, {"Typing/InputMethod", "Simple Telex"}});
        r.focus(redacted);
        CHECK(r.key(redacted, FcitxKey_q));
        CHECK(redacted.preedit() == "q");
        r.unfocus(redacted);
        return 0;
    }
#if TD_ANDROID_CONFIG
    if (!checkLogging) {
        RawConfig schema, initial;
        engine->getConfig()->dumpDescription(schema);
        engine->getConfig()->save(initial);
        for (const auto* path : {"Settings/Shortcuts", "Settings/Appearance",
                                 "Output$OutputSettings/EditAppProfiles",
                                 "Output$OutputSettings/NFD",
                                 "AndroidEditors$AndroidEditors/Bindings",
                                 "Typing$TypingSettings/InputMethod/SubConfigPath",
                                 "Lexicon$LexiconSettings/EditDictionary",
                                 "Lexicon$LexiconSettings/EditLexicon",
                                 "Lexicon$LexiconSettings/DictionaryPath",
                                 "Lexicon$LexiconSettings/ImportPath",
                                 "Lexicon$LexiconSettings/ExportPath"})
            if (schema.get(path)) {
                std::cerr << "Unexpected Android setting: " << path << '\n';
                return 1;
            }
        for (const auto* name : {"SyllableHandling", "PendingTone", "Spelling", "Restore"}) {
            const auto path = std::string("Typing$TypingSettings/") + name;
            CHECK(schema.valueByPath(path + "/IsEnum") &&
                  *schema.valueByPath(path + "/IsEnum") == "True");
            CHECK(schema.valueByPath(path + "/Enum/2"));
        }
        CHECK(!engine->getSubConfig("custom-keymap"));
        CHECK(*schema.valueByPath("Typing$TypingSettings/InputMethod/Enum/3") == "Telex + VNI");
        CHECK(*schema.valueByPath("Typing$TypingSettings/InputMethod/Enum/4") == "Telex + VNI + VIQR");
        CHECK(instance.userInterfaceManager().lookupAction("trongdong-map-telex-vni"));
        CHECK(instance.userInterfaceManager().lookupAction("trongdong-map-telex-vni-viqr"));
        CHECK(*schema.valueByPath("Typing$TypingSettings/InputMethod/Enum/5") == "Custom");
        CHECK(*schema.valueByPath("CustomKeymap$CustomKeymapSettings/Bindings/Type") ==
              "List|CustomKeymap$Bindings$CustomBinding");
        CHECK(*schema.valueByPath("CustomKeymap$CustomKeymapSettings/Bindings/ListDisplayOption") == "Key");
        CHECK(*schema.valueByPath("CustomKeymap$Bindings$CustomBinding/Key/Type") == "Key");
        CHECK(*schema.valueByPath("CustomKeymap$Bindings$CustomBinding/Action/Enum/1") == "Acute");
        CHECK(schema.get("CustomKeymap$Bindings$CustomBinding/From/Enum/0"));
        CHECK(schema.get("CustomKeymap$Bindings$CustomBinding/To/Enum/0"));
        CHECK(instance.userInterfaceManager().lookupAction("trongdong-map-custom"));
        CHECK(schema.valueByPath("Output$OutputSettings/OutputCodec/Enum/3") &&
              *schema.valueByPath("Output$OutputSettings/OutputCodec/Enum/3") == "Unicode NFD");
        for (const auto& [name, expected] : {
                 std::pair{"Profiles", "List|AndroidEditors$Profiles$AppProfile"},
                 std::pair{"Rules", "List|AndroidEditors$Rules$LexiconEntry"},
                 std::pair{"Words", "List|String"}}) {
            const auto* type = schema.valueByPath(std::string("AndroidEditors$AndroidEditors/") +
                                                  name + "/Type");
            CHECK(type && *type == expected);
            const auto* summary = schema.valueByPath(std::string("AndroidEditors$AndroidEditors/") +
                                                     name + "/ListDisplayOption");
            if (std::string_view(name) == "Profiles") {
                CHECK(summary && *summary == "AppId");
                CHECK(schema.valueByPath("AndroidEditors$Profiles$AppProfile/AppId/Type"));
                CHECK(schema.valueByPath("AndroidEditors$Profiles$AppProfile/Mode/Enum/0"));
                CHECK(schema.valueByPath("AndroidEditors$Profiles$AppProfile/Encoding/Enum/0"));
            } else if (std::string_view(name) == "Rules") {
                CHECK(summary && *summary == "Word");
                CHECK(schema.valueByPath("AndroidEditors$Rules$LexiconEntry/Kind/Enum/0"));
                CHECK(schema.valueByPath("AndroidEditors$Rules$LexiconEntry/Expansion/Type"));
            }
        }
        CHECK(initial.valueByPath("AndroidEditors/Words/0") &&
              *initial.valueByPath("AndroidEditors/Words/0") == "đắk");
        RawConfig edits;
        edits.setValueByPath("Typing/InputMethod", "Custom"); // no rules yet: keep Telex
        edits.setValueByPath("Output/OutputCodec", "Unicode NFD");
        edits.setValueByPath("AndroidEditors/Profiles/0/AppId", "org.test.editor");
        edits.setValueByPath("AndroidEditors/Profiles/0/Mode", "Default");
        edits.setValueByPath("AndroidEditors/Profiles/0/Encoding", "Unicode NFD");
        edits.setValueByPath("AndroidEditors/Rules/0/Kind", "Automatic expansion");
        edits.setValueByPath("AndroidEditors/Rules/0/Word", "dc");
        edits.setValueByPath("AndroidEditors/Rules/0/Expansion", "được | rồi");
        edits.setValueByPath("AndroidEditors/Words/0", "mới");
        edits.setValueByPath("Appearance/Language", "Vi"); // ignored on Android
        edits.setValueByPath("Lexicon/DictionaryPath", "/not/accessible");
        engine->setConfig(edits);
        engine->reloadConfig();
        RawConfig readback, persisted;
        engine->getConfig()->save(readback);
        for (const auto* path : {"Profiles/0/AppId", "Profiles/0/Mode", "Profiles/0/Encoding",
                                 "Rules/0/Kind", "Rules/0/Word", "Rules/0/Expansion", "Words/0"}) {
            const auto key = std::string("AndroidEditors/") + path;
            CHECK(readback.valueByPath(key) && *readback.valueByPath(key) == *edits.valueByPath(key));
        }
        CHECK(*readback.valueByPath("Typing/InputMethod") == "Simple Telex");
        CHECK(*readback.valueByPath("Output/OutputCodec") == "Unicode NFD");
        CHECK(readback.valueByPath("Appearance/Language") &&
              *readback.valueByPath("Appearance/Language") == "System");
        readAsIni(persisted, "conf/trongdong.conf");
        CHECK(!persisted.valueByPath("AndroidEditors/Words/0"));
        RawConfig bad;
        bad.setValueByPath("AndroidEditors/Rules/0/Kind", "no such rule");
        bad.setValueByPath("AndroidEditors/Rules/0/Word", "x");
        bad.setValueByPath("AndroidEditors/Words/0", "khác");
        engine->setConfig(bad);
        RawConfig unchanged;
        engine->getConfig()->save(unchanged);
        CHECK(*unchanged.valueByPath("AndroidEditors/Words/0") == "mới");
        RawConfig cleared;
        cleared.get("AndroidEditors/Rules", true);
        engine->setConfig(cleared);
        RawConfig empty;
        engine->getConfig()->save(empty);
        CHECK(!empty.get("AndroidEditors/Rules/0"));
        Client combined(instance, false, "android-typing-fixture");
        r.settings({{"Output/OutputCodec","Unicode"},{"Typing/InputMethod","Telex + VNI"}});
        r.focus(combined);
        r.textKeys(combined, "tieeng1");
        CHECK(combined.preedit() == "tiếng");
        r.unfocus(combined);
        r.settings({{"Typing/InputMethod","Telex + VNI + VIQR"}});
        r.focus(combined);
        r.textKeys(combined, "tieeng'");
        CHECK(combined.preedit() == "tiếng");
        r.unfocus(combined);
        RawConfig custom;
        custom.setValueByPath("Typing/InputMethod", "Custom");
        custom.setValueByPath("CustomKeymap/Bindings/0/Key", "x");
        custom.setValueByPath("CustomKeymap/Bindings/0/Action", "Acute");
        engine->setConfig(custom);
        engine->reloadConfig();
        RawConfig loadedCustom;
        engine->getConfig()->save(loadedCustom);
        CHECK(*loadedCustom.valueByPath("Typing/InputMethod") == "Custom");
        CHECK(*loadedCustom.valueByPath("CustomKeymap/Bindings/0/Key") == "x");
        auto* customAction = instance.userInterfaceManager().lookupAction("trongdong-map-custom");
        Client customClient(instance, false, "android-custom-map");
        r.settings({{"Typing/InputMethod","Simple Telex"}});
        r.focus(customClient);
        customAction->activate(&customClient);
        CHECK(customAction->isChecked(&customClient));
        r.textKeys(customClient, "ax");
        CHECK(customClient.preedit() == "á");
        r.unfocus(customClient);
        RawConfig invalidCustom;
        invalidCustom.setValueByPath("CustomKeymap/Bindings/0/Key", "Control+x");
        invalidCustom.setValueByPath("CustomKeymap/Bindings/0/Action", "Acute");
        engine->setConfig(invalidCustom);
        RawConfig stillCustom;
        engine->getConfig()->save(stillCustom);
        CHECK(*stillCustom.valueByPath("CustomKeymap/Bindings/0/Key") == "x");
        RawConfig removedCustom;
        removedCustom.get("CustomKeymap/Bindings", true);
        engine->setConfig(removedCustom);
        engine->reloadConfig();
        RawConfig fallback;
        engine->getConfig()->save(fallback);
        CHECK(*fallback.valueByPath("Typing/InputMethod") == "Simple Telex");
        CHECK(!fallback.get("CustomKeymap/Bindings/0"));

        Client typing(instance, false, "android-typing-regression");
        r.settings({{"Typing/InputMethod","Telex + VNI"}});
        r.focus(typing);
        auto& manager = instance.userInterfaceManager();
        auto* syllables = manager.lookupAction("trongdong-syllables");
        auto* freeMarking = manager.lookupAction("trongdong-syllables-1");
        auto* syllablesOff = manager.lookupAction("trongdong-syllables-0");
        const auto actions = typing.statusArea().actions(StatusGroup::InputMethod);
        CHECK(syllables && freeMarking && syllablesOff);
        CHECK(std::find(actions.begin(), actions.end(), syllables) != actions.end());
        const auto supportedIcon = [](const std::string& icon) {
            return icon == "document-edit" || icon == "character-set" ||
                   icon == "edit-find" || icon == "tools-check-spelling";
        };
        for (auto* action : actions) {
            CHECK(supportedIcon(action->icon(&typing)));
            if (auto* menu = action->menu()) {
                for (const auto* entry : menu->actions())
                    CHECK(supportedIcon(entry->icon(&typing)));
            }
        }
        CHECK(manager.lookupAction("trongdong-mode")->icon(&typing) == "document-edit");
        CHECK(manager.lookupAction("trongdong-codec")->icon(&typing) == "character-set");
        CHECK(manager.lookupAction("trongdong-spelling")->icon(&typing) == "tools-check-spelling");
        CHECK(manager.lookupAction("trongdong-dictionary")->icon(&typing) == "edit-find");
        freeMarking->activate(&typing);
        CHECK(freeMarking->isChecked(&typing));
        engine->reloadConfig();
        CHECK(freeMarking->isChecked(&typing));
        syllablesOff->activate(&typing);
        CHECK(syllablesOff->isChecked(&typing));
        r.textKeys(typing, "dd d9 class password press coffee");
        CHECK(typing.preedit() == "coffee" && typing.text == "đ đ class password press ");
        CHECK(r.key(typing, FcitxKey_space) && typing.text == "đ đ class password press coffee ");
        r.unfocus(typing);
        return 0;
    }
#endif
    const auto* systemLanguage = std::getenv("LANGUAGE");
    const auto oldLanguage = systemLanguage ? std::string(systemLanguage) : std::string{};
    const bool hadLanguage = systemLanguage != nullptr;
    const auto checkLocale = [&](const char* modeName, const char* styleName) {
        RawConfig description;
        engine->getConfig()->dumpDescription(description);
        const auto* mode = description.valueByPath("Output$OutputSettings/Mode/Description");
        const auto* style =
            description.valueByPath("Typing$TypingSettings/SyllableHandling/Description");
        CHECK(mode && *mode == modeName && style && *style == styleName);
        CHECK(!description.get("Output$OutputSettings/NFD"));
    };
    CHECK(setenv("LANGUAGE", "vi_VN:en", 1) == 0);
    r.settings({{"Appearance/Language","System"}});
    checkLocale("Chế độ gõ", "Xử lý âm tiết");
    r.settings({{"Appearance/Language","En"}});
    checkLocale("Output mode", "Syllable handling");
    CHECK(setenv("LANGUAGE", "en", 1) == 0);
    r.settings({{"Appearance/Language","Vi"}});
    engine->reloadConfig();
    checkLocale("Chế độ gõ", "Xử lý âm tiết");
    {
        RawConfig saved, description;
        readAsIni(saved, "conf/trongdong.conf");
        engine->getConfig()->dumpDescription(description);
        const auto* language = saved.valueByPath("Appearance/Language");
        CHECK(language && *language == "Vi");
        const auto* label =
            description.valueByPath("Typing$TypingSettings/SyllableHandling/EnumI18n/1");
        CHECK(label && *label == "Đặt dấu tự do");
        RawConfig profilesDescription;
        const auto* profiles = engine->getSubConfig("app-profiles");
        CHECK(profiles && !description.get("Settings/AppProfiles"));
        profiles->dumpDescription(profilesDescription);
        const auto* profilesButton = description.valueByPath("Output$OutputSettings/EditAppProfiles/Description");
        CHECK(profilesButton && *profilesButton == "Sửa hồ sơ ứng dụng…");
        const auto* modeHelp = profilesDescription.valueByPath("AppProfiles$AppProfile/Mode/Tooltip");
        CHECK(modeHelp && *modeHelp == "Mặc định dùng chế độ gõ chung.");
        const auto* modeTitle = profilesDescription.valueByPath("AppProfiles$AppProfile/Mode/Description");
        CHECK(modeTitle && *modeTitle == "Chế độ gõ");
        const auto map = description.get("Typing$TypingSettings/InputMethod");
        CHECK(map && !description.get("Typing$TypingSettings/EditCustomKeymap"));
        CHECK(map->valueByPath("Enum/3") && *map->valueByPath("Enum/3") == "Telex + VNI");
        CHECK(map->valueByPath("Enum/4") && *map->valueByPath("Enum/4") == "Telex + VNI + VIQR");
        CHECK(map->valueByPath("Enum/5") && *map->valueByPath("Enum/5") == "Custom");
        CHECK(map->valueByPath("EnumI18n/5") && *map->valueByPath("EnumI18n/5") == "Tự đặt");
        CHECK(map->valueByPath("SubConfigPath/5") &&
              *map->valueByPath("SubConfigPath/5") == "fcitx://config/addon/trongdong/custom-keymap");
        for (unsigned i = 0; i < 5; ++i)
            CHECK(!map->valueByPath("SubConfigPath/" + std::to_string(i)));
        const auto* custom = engine->getSubConfig("custom-keymap");
        CHECK(custom && !engine->getSubConfig("missing"));
        RawConfig customSchema;
        custom->dumpDescription(customSchema);
        const auto* keyType = customSchema.valueByPath("Bindings$CustomBinding/Key/Type");
        CHECK(keyType && *keyType == "Key");
        const auto* action = customSchema.valueByPath("Bindings$CustomBinding/Action/EnumI18n/1");
        CHECK(action && *action == "Dấu sắc");
        const auto* stable = description.valueByPath("Typing$TypingSettings/SyllableHandling/Enum/1");
        CHECK(stable && *stable == "Free Marking");
        const auto* profile = profilesDescription.valueByPath("AppProfiles$AppProfile/Mode/EnumI18n/0");
        CHECK(profile && *profile == "Mặc định");
        Client localized(instance, false, "localized-menu");
        r.focus(localized);
        auto& uim = instance.userInterfaceManager();
        CHECK(uim.lookupAction("trongdong-map")->shortText(&localized) == "Kiểu gõ: Telex giản lược");
        CHECK(uim.lookupAction("trongdong-codec")->shortText(&localized) == "Bảng mã: Unicode");
        CHECK(uim.lookupAction("trongdong-mode")->shortText(&localized) == "Chế độ gõ: Gạch chân");
        CHECK(uim.lookupAction("trongdong-mode-global")->shortText(&localized) ==
              "Dùng chế độ gõ chung cho ứng dụng này");
        r.unfocus(localized);
    }
    if (hadLanguage) {
        CHECK(setenv("LANGUAGE", oldLanguage.c_str(), 1) == 0);
    } else {
        CHECK(unsetenv("LANGUAGE") == 0);
    }
    r.settings({{"Appearance/Language","En"}});
    {
        RawConfig defaults;
        engine->getConfig()->save(defaults);
        CHECK(defaults.valueByPath("Typing/Spelling") && *defaults.valueByPath("Typing/Spelling")=="Relaxed");
        CHECK(defaults.valueByPath("Typing/Restore") && *defaults.valueByPath("Typing/Restore")=="Immediate");
        CHECK(defaults.valueByPath("Typing/ModernTone") && *defaults.valueByPath("Typing/ModernTone")=="False");

        Client defaultsClient(instance,false,"default-settings");
        r.focus(defaultsClient);
        r.textKeys(defaultsClient,"hoaf");
        CHECK(defaultsClient.preedit()=="hòa");
        CHECK(r.key(defaultsClient,FcitxKey_space) && defaultsClient.text=="hòa ");
        r.textKeys(defaultsClient,"thuyr");
        CHECK(defaultsClient.preedit()=="thủy");
        r.unfocus(defaultsClient);
        r.settings({{"Typing/InputMethod","VNI"}});
        r.focus(defaultsClient);
        r.textKeys(defaultsClient,"fcitx5");
        CHECK(defaultsClient.preedit()=="fcitx5");
        CHECK(r.key(defaultsClient,FcitxKey_space) && defaultsClient.text=="hòa fcitx5 ");
        r.unfocus(defaultsClient);
    }
    r.settings({{"Typing/InputMethod","Simple Telex"}});
    if (!discover) {
        Client switching(instance, false, "settle-preedit");
        r.focus(switching);
        r.textKeys(switching, "boot");
        CHECK(switching.preedit() == "bôt");
        InputContextEvent switchingEvent(&switching, EventType::InputContextSwitchInputMethod);
        engine->deactivate(r.entry, switchingEvent);
        CHECK(switching.text == "boot" && switching.commits == 1 && switching.preedit().empty());
        switching.focusOut();
    }

    r.settings({{"Typing/Spelling","Off"},{"Typing/Restore","Off"},{"Typing/ModernTone","False"}});
    {
        Client deletion(instance,true,"visible-backspace");
        r.settings({{"Typing/InputMethod","VNI"}});
        r.focus(deletion);
        r.textKeys(deletion,"go64");
        CHECK(deletion.preedit()=="gỗ");
        CHECK(r.key(deletion,FcitxKey_BackSpace) && deletion.preedit()=="g");
        CHECK(r.key(deletion,FcitxKey_space) && deletion.text=="g ");
        r.unfocus(deletion);
        r.settings({{"Output/Mode","Surrounding"},{"Output/OutputCodec","Unicode NFD"}});
        deletion.setText("⟂-right",1,1);
        r.focus(deletion);
        r.textKeys(deletion,"go64");
        CHECK(deletion.text=="⟂go\u0302\u0303-right");
        const auto deletes=deletion.deletes;
        CHECK(r.key(deletion,FcitxKey_BackSpace) && deletion.text=="⟂go\u0302-right");
        CHECK(r.key(deletion,FcitxKey_BackSpace) && deletion.text=="⟂go-right");
        CHECK(r.key(deletion,FcitxKey_BackSpace) && deletion.text=="⟂g-right");
        CHECK(deletion.deletes==deletes+3);
        r.textKeys(deletion,"o6");
        CHECK(deletion.text=="⟂go\u0302-right");
        r.unfocus(deletion);
        Client normalized(instance,true,"app-normalizing-nfc");
        normalized.normalizeNfc=true;
        normalized.setText("🙂-right",1,1);
        r.focus(normalized);
        r.textKeys(normalized,"go64");
        CHECK(normalized.text=="🙂gỗ-right");
        CHECK(r.key(normalized,FcitxKey_BackSpace) && normalized.text=="🙂gô-right");
        CHECK(r.key(normalized,FcitxKey_BackSpace) && normalized.text=="🙂go-right");
        CHECK(r.key(normalized,FcitxKey_BackSpace) && normalized.text=="🙂g-right");
        r.textKeys(normalized,"o65");
        CHECK(normalized.text=="🙂gộ-right");
        CHECK(r.key(normalized,FcitxKey_space) && normalized.text=="🙂gộ -right");
        r.textKeys(normalized,"a1");
        CHECK(normalized.text=="🙂gộ á-right");
        CHECK(r.key(normalized,FcitxKey_space));
        r.textKeys(normalized,"a81 o71 u71");
        CHECK(normalized.text=="🙂gộ á ắ ớ ứ-right");
        CHECK(r.key(normalized,FcitxKey_BackSpace) && normalized.text=="🙂gộ á ắ ớ ư-right");
        CHECK(r.key(normalized,FcitxKey_BackSpace) && normalized.text=="🙂gộ á ắ ớ u-right");
        r.unfocus(normalized);
        Client reopen(instance,true,"surrounding-reopen");
        reopen.normalizeNfc=true;
        reopen.setCapabilityFlags(CapabilityFlags{CapabilityFlag::Preedit} | CapabilityFlag::SurroundingText |
                                  CapabilityFlag::CommitStringWithCursor);
        r.focus(reopen);
        reopen.setText("🙂tiếng Việt",3,3);
        CHECK(r.key(reopen,FcitxKey_5) && reopen.text=="🙂tiệng Việt" && reopen.cursor()==3);
        reopen.setText(reopen.text,6,6);
        CHECK(r.key(reopen,FcitxKey_2) && reopen.text=="🙂tiềng Việt" && reopen.cursor()==6);
        CHECK(r.key(reopen,FcitxKey_Escape) && reopen.text=="🙂tiệng Việt");
        CHECK(r.key(reopen,FcitxKey_space));
        CHECK(r.key(reopen,FcitxKey_5) && reopen.text=="🙂tiệng 5 Việt");
        r.unfocus(reopen);
        r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Simple Telex"},{"Output/OutputCodec","Unicode"}});
    }
    {
        r.settings({{"Output/Mode","Surrounding"},{"Typing/InputMethod","Simple Telex"},{"Output/OutputCodec","Unicode"}});
        Client completion(instance,true,"inline-completion");
        r.focus(completion);
        r.textKeys(completion,"a");
        completion.setText("abc",3,1);
        CHECK(r.key(completion,FcitxKey_n) && completion.text=="an" && !completion.deletes);
        completion.setText("anh ấy",2,6);
        CHECK(r.key(completion,FcitxKey_h) && completion.text=="anh" && !completion.deletes);
        completion.setText("anh ấy",6,3);
        CHECK(r.key(completion,FcitxKey_s) && completion.text=="anh" && !completion.deletes);
        CHECK(r.key(completion,FcitxKey_space) && completion.text=="ánh " && completion.deletes==1);
        r.unfocus(completion);

        Client refusesEmpty(instance,true,"inline-completion-refuses-empty");
        refusesEmpty.ignoreEmptyCommit = true;
        r.focus(refusesEmpty);
        r.textKeys(refusesEmpty,"a");
        refusesEmpty.setText("abc",3,1);
        CHECK(r.key(refusesEmpty,FcitxKey_s) && refusesEmpty.text=="abc" && !refusesEmpty.deletes);
        CHECK(r.key(refusesEmpty,FcitxKey_n) && refusesEmpty.forwarded.empty());
        // Autocomplete has reselected a different suggestion before the
        // empty commit was confirmed. Neither queued physical key can vanish.
        refusesEmpty.setText("address",7,1);
        CHECK(r.key(refusesEmpty,FcitxKey_h));
        CHECK(refusesEmpty.forwarded.size()==3 &&
              refusesEmpty.forwarded[0].first.sym()==FcitxKey_s &&
              refusesEmpty.forwarded[1].first.sym()==FcitxKey_n &&
              refusesEmpty.forwarded[2].first.sym()==FcitxKey_h &&
              !refusesEmpty.deletes);
        r.unfocus(refusesEmpty);
        r.settings({{"Output/Mode","Preedit"}});
    }
    {
        r.settings({{"Output/Mode","Surrounding"},{"Typing/InputMethod","VNI"},{"Output/OutputCodec","Unicode"}});
        Client cold(instance,false,"surrounding-cold-start");
        r.focus(cold);
        CHECK(!r.key(cold,FcitxKey_t));
        cold.simulate("t");
        CHECK(!r.key(cold,FcitxKey_a));
        cold.simulate("a");
        cold.setCapabilityFlags(CapabilityFlags{CapabilityFlag::Preedit} |
                                CapabilityFlag::SurroundingText);
        cold.publish();
        CHECK(r.key(cold,FcitxKey_i) && cold.text=="tai");
        CHECK(r.key(cold,FcitxKey_5) && cold.text=="tại" && cold.deletes==1);
        r.unfocus(cold);
        r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Simple Telex"}});
    }
    r.settings({{"Typing/GraphemeBackspace","False"}});

    Client a(instance,true,""), b(instance,true,""), noSur(instance,false,"");
    r.focus(a); r.textKeys(a,"tieengs");
    CHECK(a.preedit()=="tiếng"); CHECK(a.text.empty());
    CHECK(r.key(a,FcitxKey_space)); CHECK(a.text=="tiếng " && a.preedit().empty());
    CHECK(!r.key(a,FcitxKey_BackSpace)); CHECK(!r.key(a,FcitxKey_s,true));
    r.textKeys(a,"as"); CHECK(r.key(a,FcitxKey_BackSpace)); CHECK(a.preedit()=="a");
    CHECK(r.key(a,FcitxKey_BackSpace)); CHECK(a.preedit().empty()); CHECK(!r.key(a,FcitxKey_BackSpace));
    r.textKeys(a,"chaof"); CHECK(a.preedit()=="chào");
    CHECK(r.key(a,FcitxKey_period)); CHECK(a.text=="tiếng chào.");
    r.textKeys(a,"a"); CHECK(!r.key(a,FcitxKey_c,false,KeyState::Ctrl)); CHECK(a.text=="tiếng chào.a");
    r.textKeys(a,std::string(33,'b'));
    CHECK(a.text=="tiếng chào.a"+std::string(32,'b') && a.preedit()=="b");
    r.unfocus(a); r.focus(b); CHECK(a.preedit().empty() && b.preedit().empty());
    r.textKeys(b,"as"); CHECK(b.preedit()=="á");
    CHECK(r.key(b,FcitxKey_Escape) && b.preedit()=="as" && b.text.empty());
    CHECK(r.key(b,FcitxKey_Escape,false,KeyState::Repeat) && b.preedit()=="as");
    CHECK(r.key(b,FcitxKey_Escape) && b.preedit().empty() && b.text.empty());
    CHECK(!r.key(b,FcitxKey_Escape));
    r.unfocus(b);

    r.settings({{"Shortcuts/RestoreKey/0","Control+Escape"},{"Shortcuts/RestoreKey/1","Alt+Escape"}});
    Client restoreShortcut(instance,true,"restore-shortcut");
    r.focus(restoreShortcut);
    r.textKeys(restoreShortcut,"as");
    CHECK(!r.key(restoreShortcut,FcitxKey_Escape,false,KeyStates{KeyState::Ctrl} | KeyState::Alt));
    CHECK(restoreShortcut.text=="á");
    r.textKeys(restoreShortcut,"as");
    CHECK(r.key(restoreShortcut,FcitxKey_Escape));
    CHECK(restoreShortcut.preedit().empty() && restoreShortcut.text=="á");
    r.textKeys(restoreShortcut,"as");
    CHECK(r.key(restoreShortcut,FcitxKey_Escape,false,KeyState::Ctrl));
    CHECK(restoreShortcut.preedit().empty() && restoreShortcut.text=="áas");
    CHECK(!r.key(restoreShortcut,FcitxKey_Escape));
    r.unfocus(restoreShortcut);
    r.settings({{"Shortcuts/RestoreKey/0","Escape"}});

    r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Telex + VNI"}});
    r.focus(a); r.textKeys(a,"tieeng1"); CHECK(a.preedit()=="tiếng"); r.unfocus(a);
    r.focus(a); r.textKeys(a,"chaof."); CHECK(a.preedit().empty()); r.unfocus(a);
    r.settings({{"Output/Mode","Classic"},{"Typing/InputMethod","Telex + VNI + VIQR"}});
    r.focus(a); r.textKeys(a,"chaof."); CHECK(a.preedit()=="chạo"); r.unfocus(a);
    r.settings({{"Typing/InputMethod","VNI"}});
    r.focus(a); r.textKeys(a,"a10"); CHECK(a.preedit()=="a"); r.unfocus(a);
    r.settings({{"Typing/InputMethod","VIQR"}});
    r.focus(a); r.textKeys(a,"tie^ng'"); CHECK(a.preedit()=="tiếng"); r.unfocus(a);
    r.customMap({{"x", "Acute"}, {"z", "Remove tone"}, {"q", "Breve"}});
    r.settings({{"Typing/InputMethod","Custom"}});
    r.focus(a); r.textKeys(a,"axz"); CHECK(a.preedit()=="a"); r.unfocus(a);
    // Popup saves must survive reload, and an invalid rewrite must leave the old map intact.
    r.customMap({{"x", "Grave"}, {"x", "Acute"}});
    engine->reloadConfig();
    r.focus(a); r.textKeys(a,"aqx"); CHECK(a.preedit()=="ắ"); r.unfocus(a);
    r.settings({{"Typing/InputMethod","Simple Telex"},{"Typing/PendingTone","Anywhere"}});
    r.focus(a); r.textKeys(a,"sa"); CHECK(a.preedit()=="á"); r.unfocus(a);
    r.settings({{"Typing/PendingTone","Off"},{"Output/OutputCodec","Unicode NFD"}});
    r.focus(a); r.textKeys(a,"aws"); CHECK(a.preedit()=="a\u0306\u0301"); r.unfocus(a);

    r.settings({{"Output/Mode","Surrounding"},{"Output/OutputCodec","Unicode"}});
    r.focus(a);
    a.setText("👋-right",1,1);
    const auto preDeletes=a.deletes;
    r.textKeys(a,"af"); CHECK(a.preedit().empty() && a.text=="👋à-right");
    CHECK(a.deletes==preDeletes+1);
    CHECK(r.key(a,FcitxKey_BackSpace)); CHECK(a.text=="👋a-right");
    CHECK(r.key(a,FcitxKey_space)); CHECK(a.text=="👋a -right");
    a.setText("",0,0); r.textKeys(a,"as"); CHECK(a.text=="á");
    a.setText("á",0,0); // cursor moved: old suffix must never be touched
    const auto noDeletes=a.deletes;
    CHECK(!r.key(a,FcitxKey_f)); CHECK(a.text=="á" && a.preedit().empty() && a.deletes==noDeletes);
    r.unfocus(a);
    r.focus(a);
    a.setText("hello",4,2);
    CHECK(!r.key(a,FcitxKey_a) && !r.key(a,FcitxKey_s));
    CHECK(a.text=="hello" && a.preedit().empty() && a.deletes==noDeletes);
    r.unfocus(a);
    r.focus(a);
    a.setText("",0,0); a.stale=true; r.textKeys(a,"as ");
    CHECK(a.text=="a" && a.preedit().empty() && a.deletes==noDeletes);
    a.stale=false; a.publish();
    // Real update callbacks dispatch after the enclosing protocol handler.
    // Feeding a following key also services the already-confirmed queue.
    r.textKeys(a,"b");
    CHECK(a.text=="á b" && a.preedit().empty() && a.deletes==noDeletes+1);
    r.unfocus(a);
    r.focus(a); a.setText("",0,0); a.stale=true;
    r.textKeys(a,"as");
    CHECK(a.text=="a");
    CHECK(r.key(a,FcitxKey_BackSpace)); // Undo the uncommitted queued mark.
    a.stale=false; a.publish();
    CHECK(r.key(a,FcitxKey_space) && a.text=="a ");
    a.setText("",0,0); a.stale=true;
    r.textKeys(a,"as");
    r.unfocus(a);
    r.focus(a); a.stale=false; a.publish();
    CHECK(a.text=="a"); // Do not replay keys after focus is lost, even to the same field.
    r.unfocus(a);
    r.settings({{"Output/Mode","Auto"}});
    r.focus(noSur); CHECK(r.key(noSur,FcitxKey_d) && noSur.preedit()=="d");
    r.unfocus(noSur);
    r.focus(b); b.setCapabilityFlags(CapabilityFlag::PasswordOrSensitive);
    CHECK(!r.key(b,FcitxKey_a) && b.preedit().empty() && b.text.empty());
    r.unfocus(b);
    // --discover exercises the same actions through the installed addon loader.
    auto &ui=instance.userInterfaceManager();
    auto *mode=ui.lookupAction("trongdong-mode");
    auto *preedit=ui.lookupAction("trongdong-mode-preedit");
    auto *surround=ui.lookupAction("trongdong-mode-surrounding");
#if TD_WITH_EBPF
    auto *ebpf=ui.lookupAction("trongdong-mode-ebpf");
    CHECK(mode && preedit && surround && ebpf && mode->menu());
#else
    CHECK(mode && preedit && surround && mode->menu());
    CHECK(!ui.lookupAction("trongdong-mode-ebpf"));
#endif
    auto *globalMode=ui.lookupAction("trongdong-mode-global");
    std::vector<Action*> expectedModes{preedit, surround};
#if TD_WITH_EBPF
    expectedModes.push_back(ebpf);
#endif
#if TD_WITH_UINPUT
    auto *uinput = ui.lookupAction("trongdong-mode-uinput");
    CHECK(uinput);
    expectedModes.push_back(uinput);
#endif
    expectedModes.push_back(globalMode);
    CHECK(globalMode && mode->menu()->actions() == expectedModes);
#if TD_WITH_UINPUT
    {
        Client output(instance, false, "uinput-unavailable");
        r.settings({{"Output/Mode", "uinput"}, {"Output/DefaultFallback", "Preedit"}});
        r.focus(output);
        CHECK(uinput->isChecked(&output));
        CHECK(r.key(output, FcitxKey_a) && output.preedit() == "a");
        r.unfocus(output);
        r.settings({{"Output/Mode", "Preedit"}});
    }
#endif

    auto *maps=ui.lookupAction("trongdong-map");
    auto *telex=ui.lookupAction("trongdong-map-simple-telex");
    auto *fullTelex=ui.lookupAction("trongdong-map-telex");
    auto *vni=ui.lookupAction("trongdong-map-vni");
    auto *viqr=ui.lookupAction("trongdong-map-viqr");
    auto *telexVni=ui.lookupAction("trongdong-map-telex-vni");
    auto *mixed=ui.lookupAction("trongdong-map-telex-vni-viqr");
    auto *custom=ui.lookupAction("trongdong-map-custom");
    CHECK(maps && maps->menu() && telex && fullTelex && vni && viqr && telexVni && mixed && custom);
    CHECK(maps->menu()->actions()==std::vector<Action*>({telex,fullTelex,vni,viqr,telexVni,mixed,custom}));

    Client telexEditor(instance,true,"telex-preset-test");
    r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Simple Telex"}});
    r.focus(telexEditor);
    r.textKeys(telexEditor,"w");
    CHECK(telexEditor.preedit()=="w");
    fullTelex->activate(&telexEditor);
    CHECK(fullTelex->isChecked(&telexEditor) && telexEditor.text=="w");
    r.textKeys(telexEditor,"w");
    CHECK(telexEditor.preedit()=="ư");
    telex->activate(&telexEditor);
    r.unfocus(telexEditor);

    Client mapEditor(instance,true,"map-menu-test");
    r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Simple Telex"}});
    r.customMap({});
    r.focus(mapEditor);
    CHECK(telex->isChecked(&mapEditor) && maps->shortText(&mapEditor)=="Input method: Simple Telex");
    custom->activate(&mapEditor);
    CHECK(telex->isChecked(&mapEditor) && !custom->isChecked(&mapEditor));
    r.textKeys(mapEditor,"as");
    CHECK(mapEditor.preedit()=="á");
    vni->activate(&mapEditor);
    CHECK(mapEditor.text=="á" && mapEditor.preedit().empty());
    CHECK(vni->isChecked(&mapEditor) && !telex->isChecked(&mapEditor));
    CHECK(maps->shortText(&mapEditor)=="Input method: VNI");
    r.textKeys(mapEditor,"a2");
    CHECK(mapEditor.preedit()=="à");
    r.unfocus(mapEditor);
    engine->reloadConfig();
    r.focus(mapEditor);
    CHECK(vni->isChecked(&mapEditor));
    r.settings({{"Output/Mode","Surrounding"}});
    mapEditor.setText("",0,0);
    r.textKeys(mapEditor,"a2");
    CHECK(mapEditor.text=="à" && mapEditor.preedit().empty());
    telex->activate(&mapEditor);
    CHECK(r.key(mapEditor,FcitxKey_space));
    r.textKeys(mapEditor,"as");
    CHECK(mapEditor.text=="à á" && mapEditor.preedit().empty());
    r.unfocus(mapEditor);
    vni->activate(&mapEditor); // An inactive context cannot change the global map.
    CHECK(telex->isChecked(&mapEditor));

    r.settings({{"Output/Mode","Preedit"}});
    r.customMap({{"x", "Acute"}, {"z", "Remove tone"}});
    engine->reloadConfig();
    mapEditor.setText("",0,0);
    r.focus(mapEditor);
    viqr->activate(&mapEditor);
    r.textKeys(mapEditor,"a'");
    CHECK(viqr->isChecked(&mapEditor) && mapEditor.preedit()=="á");
    mixed->activate(&mapEditor);
    r.textKeys(mapEditor,"a2");
    CHECK(mixed->isChecked(&mapEditor) && mapEditor.preedit()=="à" && mapEditor.text=="á");
    custom->activate(&mapEditor);
    r.textKeys(mapEditor,"ax");
    CHECK(custom->isChecked(&mapEditor) && mapEditor.preedit()=="á" && mapEditor.text=="áà");
    telex->activate(&mapEditor);
    r.unfocus(mapEditor);

    r.settings({{"Output/Mode","Classic"},{"Shortcuts/CycleModeKey/0","Control+Alt+F6"}});
    a.setText("",0,0); r.focus(a);
    auto *codecs=ui.lookupAction("trongdong-codec");
    CHECK(codecs && codecs->menu() && codecs->menu()->actions().size()==17);
    const auto status = a.statusArea().actions(StatusGroup::InputMethod);
#if !TD_ANDROID_CONFIG
    auto* appHeading = ui.lookupAction("trongdong-app-heading");
    auto* globalHeading = ui.lookupAction("trongdong-global-heading");
    auto* separator = ui.lookupAction("trongdong-scope-separator");
    CHECK(appHeading && globalHeading && separator && separator->isSeparator());
    CHECK(status.size() > 4 && status[0] == globalHeading && status[1] == mode &&
          status[2] == codecs && status[3] == maps);
    CHECK(globalHeading->shortText(&a) == "Global settings");
    CHECK(globalHeading->icon(&a).empty() && separator->icon(&a).empty());
    for (auto* action : status) {
        if (action == globalHeading || action->isSeparator())
            continue;
        CHECK(!action->icon(&a).empty());
        if (auto* menu = action->menu()) {
            for (const auto* entry : menu->actions())
                CHECK(!entry->icon(&a).empty());
        }
    }
    CHECK(mode->icon(&a) == "document-edit");
    CHECK(codecs->icon(&a) == "character-set");
    CHECK(maps->icon(&a) == "input-keyboard");
    CHECK(preedit->icon(&a) == "format-text-underline");
    CHECK(surround->icon(&a) == "edit-find-replace");
    CHECK(globalMode->icon(&a) == "edit-undo");
#else
    CHECK(status.size() >= 13 && status[0] == mode && status[1] == codecs && status[2] == maps);
#endif
    auto* syllables = ui.lookupAction("trongdong-syllables");
    auto* freeMarking = ui.lookupAction("trongdong-syllables-1");
    auto* syllablesOff = ui.lookupAction("trongdong-syllables-0");
    CHECK(syllables && freeMarking && syllablesOff);
    CHECK(std::find(status.begin(), status.end(), syllables) != status.end());
#if TD_WITH_EBPF
    auto* fallback = ui.lookupAction("trongdong-fallback");
    CHECK(fallback && std::find(status.begin(), status.end(), fallback) == status.end());
#endif
    freeMarking->activate(&a);
    CHECK(freeMarking->isChecked(&a));
    RawConfig menuSettings;
    engine->getConfig()->save(menuSettings);
    CHECK(*menuSettings.valueByPath("Typing/SyllableHandling") == "Free Marking");
    syllablesOff->activate(&a);
    CHECK(syllablesOff->isChecked(&a));
    CHECK(mode->shortText(&a)=="Mode: Preedit" && preedit->isChecked(&a));
    r.textKeys(a,"as");
    const auto before=a.commits;
    surround->activate(&a);
    CHECK(surround->isChecked(&a) && !preedit->isChecked(&a));
    CHECK(mode->shortText(&a)=="Mode: Surrounding → Preedit");
    CHECK(a.preedit()=="á" && a.commits==before);
    RawConfig saved; readAsIni(saved,"conf/trongdong.conf");
    CHECK(saved.valueByPath("Output/Mode") && *saved.valueByPath("Output/Mode")=="Surrounding");
    CHECK(r.key(a,FcitxKey_space) && a.text=="á " && a.commits==before+1);
    CHECK(mode->shortText(&a)=="Mode: Surrounding");
    const auto beforeDelete=a.deletes;
    r.textKeys(a,"af");
    CHECK(a.text=="á à" && a.preedit().empty() && a.deletes==beforeDelete+1);
    const auto beforeModeSelect=a.commits;
    preedit->activate(&a);
    CHECK(mode->shortText(&a)=="Mode: Preedit → Surrounding");
    CHECK(a.text=="á à" && a.commits==beforeModeSelect);
    CHECK(r.key(a,FcitxKey_space) && a.text=="á à " && a.commits==beforeModeSelect+1);
    CHECK(mode->shortText(&a)=="Mode: Preedit");

    r.textKeys(a,"as");
    r.settings({{"Output/Mode","Surrounding"}});
    CHECK(a.preedit()=="á" && mode->shortText(&a)=="Mode: Surrounding → Preedit");
    CHECK(r.key(a,FcitxKey_space) && a.text=="á à á " && a.commits==beforeModeSelect+2);
    r.unfocus(a);
    CHECK(a.statusArea().actions(StatusGroup::InputMethod).empty());

#if !TD_ANDROID_CONFIG
    Client sections(instance, true, "org.test.Editor");
    r.focus(sections);
    const auto grouped = sections.statusArea().actions(StatusGroup::InputMethod);
    auto* appRestore = ui.lookupAction("trongdong-restore");
    auto* appMacros = ui.lookupAction("trongdong-macros");
    auto* appSuggestions = ui.lookupAction("trongdong-suggestions");
    CHECK(appRestore && appMacros && appSuggestions);
    const std::vector<Action*> expected{
        appHeading, mode, codecs, appRestore, appMacros, appSuggestions, separator, globalHeading, maps};
    CHECK(grouped.size() > expected.size() && std::equal(expected.begin(), expected.end(), grouped.begin()));
    CHECK(appHeading->shortText(&sections) == "App: org.test.Editor");
    CHECK(!appHeading->isCheckable() && appHeading->icon(&sections).empty());
    const auto modeBeforeHeading = mode->shortText(&sections);
    appHeading->activate(&sections);
    CHECK(mode->shortText(&sections) == modeBeforeHeading);
    auto* restoreOnCommit = ui.lookupAction("trongdong-restore-1");
    auto* restoreInherit = ui.lookupAction("trongdong-restore-inherit");
    auto* macrosOff = ui.lookupAction("trongdong-macros-0");
    auto* macrosInherit = ui.lookupAction("trongdong-macros-inherit");
    auto* suggestionsOn = ui.lookupAction("trongdong-suggestions-1");
    auto* suggestionsInherit = ui.lookupAction("trongdong-suggestions-inherit");
    CHECK(restoreOnCommit && restoreInherit && macrosOff && macrosInherit && suggestionsOn && suggestionsInherit);
    const auto inheritedRestore = appRestore->shortText(&noSur);
    const auto inheritedMacros = appMacros->shortText(&noSur);
    const auto inheritedSuggestions = appSuggestions->shortText(&noSur);
    restoreOnCommit->activate(&sections);
    macrosOff->activate(&sections);
    suggestionsOn->activate(&sections);
    engine->reloadConfig();
    CHECK(restoreOnCommit->isChecked(&sections) && macrosOff->isChecked(&sections) && suggestionsOn->isChecked(&sections));
    CHECK(appRestore->shortText(&noSur) == inheritedRestore);
    CHECK(appMacros->shortText(&noSur) == inheritedMacros);
    CHECK(appSuggestions->shortText(&noSur) == inheritedSuggestions);
    restoreInherit->activate(&sections);
    macrosInherit->activate(&sections);
    suggestionsInherit->activate(&sections);
    CHECK(appRestore->shortText(&sections) == inheritedRestore);
    CHECK(appMacros->shortText(&sections) == inheritedMacros);
    CHECK(appSuggestions->shortText(&sections) == inheritedSuggestions);
    r.unfocus(sections);
    CHECK(sections.statusArea().actions(StatusGroup::InputMethod).empty());
#endif

    r.focus(noSur);
    CHECK(mode->shortText(&noSur)=="Mode: Surrounding (unavailable)");
    CHECK(!r.key(noSur,FcitxKey_a) && noSur.preedit().empty());
    CHECK(r.key(noSur,FcitxKey_F6,false,KeyStates{KeyState::Ctrl}|KeyState::Alt));
#if TD_WITH_EBPF
    auto* globalFallback = ui.lookupAction("trongdong-fallback-default");
    CHECK(globalFallback);
    const auto showsFallback = [fallback, globalFallback](Client& client) {
        const auto entries = client.statusArea().actions(StatusGroup::InputMethod);
        return std::find(entries.begin(), entries.end(),
                         client.program().empty() ? globalFallback : fallback) != entries.end();
    };
    CHECK(ebpf->isChecked(&noSur) && showsFallback(noSur));
    const auto unidentified = noSur.statusArea().actions(StatusGroup::InputMethod);
    CHECK(std::find(unidentified.begin(), unidentified.end(), fallback) == unidentified.end());
    CHECK(globalFallback->menu()->actions().size() == 3 && fallback->menu()->actions().size() == 4);
    CHECK(mode->shortText(&noSur)=="Mode: eBPF → Preedit");
    if constexpr (hasCustomModePopup<Instance>)
        CHECK(modePopup(noSur.inputPanel())=="Mode: eBPF → Preedit");
    CHECK(mode->longText(&noSur).find("eBPF")!=std::string::npos);
    preedit->activate(&a); // stale menu activation must not change preference
    CHECK(ebpf->isChecked(&noSur));
    CHECK(r.key(noSur,FcitxKey_a) && r.key(noSur,FcitxKey_s) && noSur.preedit()=="á");
    r.unfocus(noSur);
    r.focus(a);
    CHECK(mode->shortText(&a)=="Mode: eBPF → Preedit");
    CHECK(a.preedit().empty());
    a.setCapabilityFlags(CapabilityFlag::PasswordOrSensitive);
    CHECK(mode->shortText(&a)=="Mode: eBPF (unavailable)");
    CHECK(!r.key(a,FcitxKey_s) && a.text=="á à á ");
    r.unfocus(a);

    // A Preedit plan belongs to the official frontend even if the policy
    // switches lanes as the delimiter ends composition.
    Client crossMode(instance, true, "cross-mode");
    r.settings({{"Output/Mode", "Preedit"}});
    r.focus(crossMode);
    r.textKeys(crossMode, "as");
    ebpf->activate(&crossMode);
    CHECK(crossMode.preedit() == "á");
    CHECK(r.key(crossMode, FcitxKey_space) && crossMode.text == "á ");
    CHECK(mode->shortText(&crossMode) == "Mode: eBPF → Preedit");
    auto* state = crossMode.propertyAs<td::frontend::Context>("trongdong_context");
    CHECK(state);
    state->ebpfRequestId = 100;
    CHECK(!r.key(crossMode, FcitxKey_Tab) && state->ebpfRequestId == 0);
    state->ebpfRequestId = 101;
    CHECK(r.key(crossMode, FcitxKey_F6, false, KeyStates{KeyState::Ctrl} | KeyState::Alt));
#if TD_WITH_UINPUT
    CHECK(uinput->isChecked(&crossMode) && state->ebpfRequestId == 0);
#else
    CHECK(preedit->isChecked(&crossMode) && state->ebpfRequestId == 0);
#endif
    ebpf->activate(&crossMode);
    state->ebpfRequestId = 102;
    CHECK(r.key(crossMode, FcitxKey_a));
    CHECK(state->ebpfRequestId == 0 && state->heldKeys.empty());
    CHECK(r.key(crossMode, FcitxKey_f));
    CHECK(crossMode.preedit() == "à");
    CHECK(r.key(crossMode, FcitxKey_space));
    CHECK(crossMode.text == "á à " && crossMode.preedit().empty());
    // The smoke runner deliberately has no daemon. A lost in-flight edit may
    // be ambiguous, but queued keys did not reach it and must be returned in
    // order with their original key code, modifiers and timestamp.
    state->ebpfRequestId = 103;
    state->heldProgram = crossMode.program();
    const Key firstHeld(FcitxKey_B, KeyState::Shift, 56);
    const Key secondHeld(FcitxKey_BackSpace, KeyStates{}, 22);
    state->heldKeys.push_back({'B', firstHeld, 314, true});
    state->heldKeys.push_back({8, secondHeld, 315, true});
    CHECK(!r.key(crossMode, FcitxKey_Tab));
    CHECK(state->ebpfRequestId == 0 && state->heldKeys.empty());
    CHECK(crossMode.forwarded.size() == 2);
    CHECK(crossMode.forwarded[0].first == firstHeld && crossMode.forwarded[0].second == 314);
    CHECK(crossMode.forwarded[1].first == secondHeld && crossMode.forwarded[1].second == 315);

    state->ebpfRequestId = 104;
    state->heldProgram = crossMode.program();
    state->heldKeys.push_back({'a', Key(FcitxKey_a), 316, true}); // A key held while the previous field was editable.
    crossMode.setCapabilityFlags(CapabilityFlag::PasswordOrSensitive);
    CHECK(state->ebpfRequestId == 0 && state->heldKeys.empty());
    CHECK(!r.key(crossMode, FcitxKey_s) && state->heldKeys.empty());
    CHECK(crossMode.forwarded.size() == 2);
    r.unfocus(crossMode);

    Client noFallback(instance, false, "no-preedit-fallback");
    noFallback.setCapabilityFlags(CapabilityFlags{});
    r.focus(noFallback);
    ebpf->activate(&noFallback);
    CHECK(mode->shortText(&noFallback) == "Mode: eBPF (unavailable)");
    CHECK(!r.key(noFallback, FcitxKey_a) && !r.key(noFallback, FcitxKey_BackSpace) &&
          !r.key(noFallback, FcitxKey_space));
    CHECK(noFallback.text.empty() && noFallback.preedit().empty());
    r.unfocus(noFallback);

    // App overrides are isolated even though both use the same addon.
    Client appA(instance,false,"mode-a"), appB(instance,false,"mode-b");
    r.settings({{"Output/Mode","Preedit"}});
    r.focus(appA); ebpf->activate(&appA);
    CHECK(mode->shortText(&appA)=="Mode: eBPF → Preedit");
    const auto scoped = appA.statusArea().actions(StatusGroup::InputMethod);
    auto* keymapAction = ui.lookupAction("trongdong-keymap");
    auto* eraseAction = ui.lookupAction("trongdong-nfd-erase");
    auto* layoutAction = ui.lookupAction("trongdong-keymap-layout");
    const auto position = [&](auto* action) { return std::find(scoped.begin(), scoped.end(), action); };
    CHECK(position(fallback) < position(separator) && position(keymapAction) < position(separator) &&
          position(eraseAction) < position(separator));
    CHECK(!layoutAction);
    CHECK(position(globalFallback) == scoped.end());
    auto* appFallback = ui.lookupAction("trongdong-fallback-0");
    auto* appErase = ui.lookupAction("trongdong-nfd-erase-0");
    auto* appAuto = ui.lookupAction("trongdong-keymap-0");
    CHECK(appAuto && appAuto->shortText(&appA) == "Auto");
    auto* appExtended = ui.lookupAction("trongdong-keymap-1");
    auto* inheritKeymap = ui.lookupAction("trongdong-keymap-inherit");
    auto* inheritFallback = ui.lookupAction("trongdong-fallback-inherit");
    auto* inheritErase = ui.lookupAction("trongdong-nfd-erase-inherit");
    CHECK(appFallback && appErase && inheritFallback && inheritErase);
    CHECK(appExtended && inheritKeymap && appExtended->shortText(&appA) == "Extended");
    appExtended->activate(&appA);
    CHECK(appExtended->isChecked(&appA) && !appExtended->isChecked(&appB));
    appFallback->activate(&appA);
    appErase->activate(&appA);
    CHECK(appFallback->isChecked(&appA) && appErase->isChecked(&appA));
    CHECK(!appFallback->isChecked(&a) && !appErase->isChecked(&a));
    engine->reloadConfig();
    CHECK(appFallback->isChecked(&appA) && appErase->isChecked(&appA));
    CHECK(appExtended->isChecked(&appA) && !appExtended->isChecked(&appB));
    inheritKeymap->activate(&appA);
    CHECK(!appExtended->isChecked(&appA));
    inheritFallback->activate(&appA);
    inheritErase->activate(&appA);
    CHECK(!appFallback->isChecked(&appA) && !appErase->isChecked(&appA));
    r.unfocus(appA);
    r.focus(appB); CHECK(mode->shortText(&appB)=="Mode: Preedit"); r.unfocus(appB);
    r.focus(appA); CHECK(ebpf->isChecked(&appA)); r.unfocus(appA);

    // A daemon outage can use Preedit, never Surrounding.
    Client verified(instance,true,"verified-editor");
    r.focus(verified); ebpf->activate(&verified);
    CHECK(mode->shortText(&verified)=="Mode: eBPF → Preedit");
    CHECK(showsFallback(verified));
    surround->activate(&verified);
    CHECK(!showsFallback(verified));
    r.textKeys(verified,"as");
    CHECK(verified.text=="á" && verified.deletes==1);
    CHECK(r.key(verified,FcitxKey_space) && verified.text=="á ");
    ebpf->activate(&verified);
    CHECK(mode->shortText(&verified)=="Mode: eBPF → Preedit");
    r.unfocus(verified);
#else
#if TD_WITH_UINPUT
    CHECK(uinput->isChecked(&noSur));
    if constexpr (hasCustomModePopup<Instance>)
        CHECK(modePopup(noSur.inputPanel())=="Mode: uinput → Preedit");
#else
    CHECK(preedit->isChecked(&noSur));
    if constexpr (hasCustomModePopup<Instance>)
        CHECK(modePopup(noSur.inputPanel())=="Mode: Preedit");
#endif
    CHECK(r.key(noSur,FcitxKey_a) && r.key(noSur,FcitxKey_s) && noSur.preedit()=="á");
    r.unfocus(noSur);
    Client appA(instance,true,"mode-a"), appB(instance,true,"mode-b");
    r.settings({{"Output/Mode","Preedit"}});
    r.focus(appA);
    surround->activate(&appA);
    CHECK(surround->isChecked(&appA));
    r.unfocus(appA);
    r.focus(appB);
    CHECK(preedit->isChecked(&appB));
    r.unfocus(appB);
#endif

    Client editor(instance,false,"lexicon-test");
    RawConfig lexicon;
    lexicon.setValueByPath("Entries/0/Kind", "Automatic expansion");
    lexicon.setValueByPath("Entries/0/Word", "bt");
    lexicon.setValueByPath("Entries/0/Expansion", "viết luôn");
    lexicon.setValueByPath("Entries/1/Kind", "Expand on shortcut");
    lexicon.setValueByPath("Entries/1/Word", "se");
    lexicon.setValueByPath("Entries/1/Expansion", "chỉ riêng");
    lexicon.setValueByPath("Entries/2/Kind", "Keep original keys");
    lexicon.setValueByPath("Entries/2/Word", "as");
    lexicon.setValueByPath("Entries/3/Kind", "Accept word");
    lexicon.setValueByPath("Entries/3/Word", "tiếng");
    lexicon.setValueByPath("Entries/4/Kind", "Automatic expansion");
    lexicon.setValueByPath("Entries/4/Word", "path");
    lexicon.setValueByPath("Entries/4/Expansion", "C:\\tmp\tA\nB");
    engine->setSubConfig("lexicon", lexicon);
    engine->reloadConfig();
    RawConfig savedLexicon;
    engine->getSubConfig("lexicon")->save(savedLexicon);
    bool foundEscapedExpansion = false;
    CHECK(savedLexicon.get("Entries"));
    savedLexicon.get("Entries")->visitSubItems(
        [&](const RawConfig& row, const std::string&) {
            const auto* word = row.valueByPath("Word");
            const auto* expansion = row.valueByPath("Expansion");
            if (word && *word == "path")
                foundEscapedExpansion = expansion && *expansion == "C:\\tmp\tA\nB";
            return true;
        });
    CHECK(foundEscapedExpansion);
    r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Simple Telex"},{"Lexicon/MacrosAuto","True"},
                {"Lexicon/Suggestions","True"}, {"Shortcuts/MacroKey/0","Control+Alt+M"},
                {"Shortcuts/RestoreKey/0","Control+Alt+R"},{"Shortcuts/ToggleKey/0","Control+Alt+T"}});
    r.focus(editor);
    r.textKeys(editor,"bt"); CHECK(r.key(editor,FcitxKey_space));
    CHECK(editor.text=="viết luôn " && editor.preedit().empty());
    r.textKeys(editor,"se");
    CHECK(r.key(editor,FcitxKey_M,false,KeyStates{KeyState::Ctrl}|KeyState::Alt));
    CHECK(editor.text=="viết luôn chỉ riêng");
    r.textKeys(editor,"as"); CHECK(editor.preedit()=="as");
    CHECK(r.key(editor,FcitxKey_space)); CHECK(editor.text=="viết luôn chỉ riêngas ");
    r.textKeys(editor,"af"); CHECK(editor.preedit()=="à");
    CHECK(r.key(editor,FcitxKey_R,false,KeyStates{KeyState::Ctrl}|KeyState::Alt));
    CHECK(editor.text=="viết luôn chỉ riêngas af");
    CHECK(!r.key(editor,FcitxKey_space)); // separate from temporarily literal Raw
    r.textKeys(editor,"ti");
    const auto desktopCandidates = editor.inputPanel().candidateList();
    CHECK(desktopCandidates && desktopCandidates->candidate(0).text().toString()=="tiếng");
    CHECK(r.key(editor,FcitxKey_1,false,KeyState::Alt));
    CHECK(editor.text=="viết luôn chỉ riêngas aftiếng");
    CHECK(!editor.inputPanel().candidateList());
    r.textKeys(editor,"as"); CHECK(editor.preedit()=="as");
    CHECK(!r.key(editor,FcitxKey_T,false,KeyStates{KeyState::Ctrl}|KeyState::Alt));
    r.unfocus(editor);
    editor.setText("",0,0);
    r.focus(editor);
    r.textKeys(editor,"af"); CHECK(editor.preedit()=="à");
    r.unfocus(editor);

    const char *sandbox=std::getenv("XDG_RUNTIME_DIR");
    CHECK(sandbox);
    // Android renders CandidateList, not auxDown, in its suggestion bar.
    const auto candidateDict = std::string(sandbox) + "/candidate-dictionary.txt";
    { std::ofstream file(candidateDict); file << "bạn\nbàn\ntiếng\nđường\n"; CHECK(file.good()); }
    r.settings({{"Output/Mode","Preedit"},{"Lexicon/Suggestions","True"},
                {"Lexicon/CommonDictionary","True"},{"Lexicon/DictionaryPath",candidateDict.c_str()}});
    Client android(instance,true,"android-suggestions","androidfrontend");
    r.focus(android);
    r.textKeys(android,"ban");
    const auto candidates = android.inputPanel().candidateList();
    CHECK(candidates && candidates->toBulk()->totalSize()>3 && android.inputPanel().auxDown().empty());
    CHECK(candidates->candidate(0).text().toString()=="bàn");
    CHECK(candidates->candidate(1).text().toString()=="bạn");
    candidates->candidate(1).select(&android);
    CHECK(android.text=="bạn" && android.preedit().empty() && !android.inputPanel().candidateList());
    r.textKeys(android,"ti");
    const auto stale = android.inputPanel().candidateList();
    CHECK(stale && stale->candidate(0).text().toString()=="tiếng");
    CHECK(r.key(android,FcitxKey_Escape));
    stale->candidate(0).select(&android);
    CHECK(android.text=="bạn" && !android.inputPanel().candidateList());
    r.textKeys(android,"banf");
    CHECK(android.preedit()=="bàn" && android.inputPanel().candidateList());
    CHECK(r.key(android,FcitxKey_Escape));
    r.textKeys(android,"tieeng");
    auto shaped = android.inputPanel().candidateList();
    CHECK(shaped && shaped->toBulk()->totalSize()>1 && shaped->candidate(0).text().toString()=="tiếng");
    CHECK(r.key(android,FcitxKey_Escape));
    r.textKeys(android,"duong");
    auto barred = android.inputPanel().candidateList();
    CHECK(barred && barred->candidate(0).text().toString()=="đường");
    CHECK(r.key(android,FcitxKey_Escape));
    r.unfocus(android);
    Client desktopPaging(instance, true, "desktop-suggestion-pages");
    r.focus(desktopPaging);
    r.textKeys(desktopPaging,"ban");
    const auto paged = desktopPaging.inputPanel().candidateList();
    CHECK(paged && paged->toPageable()->hasNext());
    CHECK(r.key(desktopPaging,FcitxKey_Page_Down));
    CHECK(paged->toPageable()->currentPage()==1);
    const auto pageWord = paged->candidate(0).text().toString();
    CHECK(r.key(desktopPaging,FcitxKey_1,false,KeyState::Alt));
    CHECK(desktopPaging.text==pageWord && !desktopPaging.inputPanel().candidateList());
    r.unfocus(desktopPaging);
    r.settings({{"Output/Mode","Surrounding"}});
    android.setText("",0,0);
    r.focus(android);
    android.surroundingText().invalidate();
    android.updateSurroundingText();
    r.textKeys(android,"ban");
    CHECK(android.text.empty() && android.preedit()=="ban");
    const auto fallbackCandidates = android.inputPanel().candidateList();
    CHECK(fallbackCandidates && fallbackCandidates->toBulk()->totalSize()>3);
    fallbackCandidates->candidate(1).select(&android);
    CHECK(android.text=="bạn" && android.preedit().empty() && !android.inputPanel().candidateList());
    android.setText("ban",3,3);
    const auto previousDeletes = android.deletes;
    r.textKeys(android,"f");
    CHECK(android.text=="bàn" && android.preedit().empty() && android.deletes > previousDeletes);

    // A different Android editor represents a fresh tap. It has already
    // displayed two literal tone keys while its first read was in flight.
    r.unfocus(android);
    Client optimistic(instance,true,"android-optimistic","androidfrontend");
    optimistic.setText("banfs",5,5);
    r.focus(optimistic);
    const std::vector<uint32_t> tones{'f','s'};
    using CanEdit = bool(InputContext*, uint32_t);
    using Reconcile = bool(InputContext*, const std::vector<uint32_t>&, const std::string&, uint32_t);
    CHECK(engine->callWithSignature<CanEdit>("Addon::androidReopenKey", &optimistic, 'f'));
    CHECK(!engine->callWithSignature<CanEdit>("Addon::androidReopenKey", &optimistic, 'k'));
    CHECK(!engine->callWithSignature<Reconcile>("Addon::androidReopenEcho", &optimistic, tones, "bom", 3));
    CHECK(optimistic.text=="banfs" && optimistic.deletes==0);
    CHECK(engine->callWithSignature<Reconcile>("Addon::androidReopenEcho", &optimistic, tones, "ban", 3));
    CHECK(optimistic.text=="bán" && optimistic.deletes==1);
    optimistic.setText("bafjn",4,4);
    const std::vector<uint32_t> middle{'f','j'};
    CHECK(engine->callWithSignature<Reconcile>("Addon::androidReopenEcho", &optimistic, middle, "ban", 2));
    CHECK(optimistic.text=="bạn" && optimistic.cursor()==2 && optimistic.deletes==2);
    r.unfocus(optimistic);

    // An unacknowledged edit of "tiếng" must not block explicit correction
    // of "việt" at a later tap. Strict spelling still allows fixing an
    // imported word; it is not a gate on importing the editor snapshot.
    r.settings({{"Typing/Spelling","Strict"},{"Typing/InputMethod","Simple Telex"}});
    Client consecutive(instance,true,"android-consecutive-taps","androidfrontend");
    consecutive.setText("tiếng việt",5,5);
    r.focus(consecutive);
    consecutive.stale=true;
    r.textKeys(consecutive,"f");
    CHECK(consecutive.text=="tiềng việt");
    CHECK(engine->callWithSignature<CanEdit>("Addon::androidReopenKey", &consecutive, 'f'));
    consecutive.stale=false;
    consecutive.setText("tiềng việtf",11,11);
    const std::vector<uint32_t> huyen{'f'};
    CHECK(!engine->callWithSignature<Reconcile>("Addon::androidReopenEcho", &consecutive, huyen,
                                                "tiếng việt", 10));
    CHECK(consecutive.text=="tiềng việtf");
    CHECK(engine->callWithSignature<Reconcile>("Addon::androidReopenEcho", &consecutive, huyen,
                                               "tiềng việt", 10));
    CHECK(consecutive.text=="tiềng viềt");
    r.unfocus(consecutive);

    Client repair(instance,true,"android-repair-viet","androidfrontend");
    repair.setText("viềt",4,4);
    r.focus(repair);
    r.textKeys(repair,"j");
    CHECK(repair.text=="việt");
    r.unfocus(repair);
    r.settings({{"Output/Mode","Preedit"},{"Lexicon/CommonDictionary","False"},{"Lexicon/DictionaryPath",""}});
    CHECK(std::remove(candidateDict.c_str())==0);

    const auto imported=std::string(sandbox)+"/aux-import.tsv";
    const auto exported=std::string(sandbox)+"/aux-export.tsv";
    { std::ofstream file(imported); file << "macro\tbrb\tquay lại ngay\n"; CHECK(file.good()); }
    r.settings({{"Lexicon/ImportPath",imported.c_str()},{"Lexicon/ExportPath",exported.c_str()}});
    { std::ifstream file(exported);
      const std::string payload((std::istreambuf_iterator<char>(file)),{});
      CHECK(payload.find("macro\tbrb\tquay lại ngay")!=std::string::npos); }
    CHECK(std::remove(imported.c_str())==0);
    engine->reloadConfig(); // imported data is persisted; the file is no longer present
    Client afterReload(instance,false,"post-import");
    r.focus(afterReload); r.textKeys(afterReload,"brb");
    CHECK(r.key(afterReload,FcitxKey_space) && afterReload.text=="quay lại ngay ");
    r.unfocus(afterReload);

    // Native syllable handling, exercised through the actual addon.
    RawConfig syllableDescription;
    engine->getConfig()->dumpDescription(syllableDescription);
    const auto syllable = syllableDescription.get("Typing$TypingSettings/SyllableHandling");
    CHECK(syllable);
    const auto checkValue = [](const RawConfig& conf, const char* path, const char* expected) {
        const auto* value = conf.valueByPath(path);
        if (!value || *value != expected) {
            std::cerr << path << ": expected " << expected << ", got "
                      << (value ? *value : "(missing)") << '\n';
            std::exit(1);
        }
    };
    checkValue(*syllable, "Enum/0", "Off");
    checkValue(*syllable, "Enum/1", "Free Marking");
    checkValue(*syllable, "Enum/2", "Auto Segment");
    CHECK(!syllableDescription.get("Typing$TypingSettings/FreeMarking"));
    CHECK(!syllableDescription.get("Typing$TypingSettings/AutoSegment"));
    checkValue(*syllable, "DefaultValue", "Off");
    const auto checkSyllableReload = [&](const char* expected) {
        RawConfig ini, current;
        readAsIni(ini, "conf/trongdong.conf");
        const auto checkSelection = [&](const RawConfig& config) {
            const auto* value = config.valueByPath("Typing/SyllableHandling");
            if (value || std::string_view(expected) != "Off")
                checkValue(config, "Typing/SyllableHandling", expected);
        };
        checkSelection(ini);
        engine->reloadConfig();
        engine->getConfig()->save(current);
        checkSelection(current);
    };
    Client seg(instance,true,"segment-editor");
    r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Simple Telex"},
                {"Typing/SyllableHandling","Auto Segment"},{"Lexicon/CommonDictionary","True"},
                {"Typing/Spelling","Off"},{"Typing/Restore","Off"}});
    checkSyllableReload("Auto Segment");
    r.focus(seg);
    r.textKeys(seg,"aaa");CHECK(seg.preedit()=="aa");
    CHECK(r.key(seg,FcitxKey_space) && seg.text=="aa ");
    r.textKeys(seg,"goxtieengsvieetj");CHECK(seg.preedit()=="gõtiếngviệt");
    CHECK(r.key(seg,FcitxKey_space) && seg.text=="aa gõtiếngviệt ");
    r.unfocus(seg);
    r.settings({{"Output/Mode","Surrounding"},{"Typing/SyllableHandling","Auto Segment"}});
    seg.setText("",0,0);r.focus(seg);
    r.textKeys(seg,"goxtieengsvieetj");CHECK(seg.text=="gõtiếngviệt" && seg.preedit().empty());
    CHECK(r.key(seg,FcitxKey_space) && seg.text=="gõtiếngviệt ");
    r.unfocus(seg);
    r.settings({{"Output/Mode","Preedit"},{"Typing/SyllableHandling","Free Marking"},{"Typing/Spelling","Strict"}});
    checkSyllableReload("Free Marking");
    seg.setText("",0,0);r.focus(seg);
    r.textKeys(seg,"iaa");CHECK(seg.preedit()=="iâ");
    r.unfocus(seg);
    r.settings({{"Typing/SyllableHandling","Off"},{"Typing/Spelling","Off"},{"Lexicon/CommonDictionary","False"}});

    checkSyllableReload("Off");

    Client prefix(instance,true,"syllable-prefix-editor");
    r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","VNI"},
                {"Typing/Spelling","Strict"},{"Typing/Restore","Immediate"}});
    r.focus(prefix);
    r.textKeys(prefix,"a6");
    CHECK(prefix.preedit()=="â");
    CHECK(r.key(prefix,FcitxKey_space) && prefix.text=="â ");
    r.textKeys(prefix,"da69");
    CHECK(prefix.preedit()=="đâ");
    r.textKeys(prefix,"u");
    CHECK(r.key(prefix,FcitxKey_space) && prefix.text=="â đâu ");
    r.unfocus(prefix);

    // In Strict mode the checkbox only relaxes initial consonants.
    Client foreign(instance,true,"foreign-onset-editor");
    r.settings({{"Output/Mode","Preedit"},{"Typing/InputMethod","Simple Telex"},{"Typing/Spelling","Strict"},{"Typing/Restore","OnCommit"}});
    r.focus(foreign);
    r.textKeys(foreign,"zuif");
    CHECK(r.key(foreign,FcitxKey_space) && foreign.text=="zuif ");
    r.unfocus(foreign);
    r.settings({{"Typing/ForeignOnset","True"}});
    engine->reloadConfig();
    foreign.setText("",0,0); r.focus(foreign);
    r.textKeys(foreign,"fenes");
    CHECK(r.key(foreign,FcitxKey_space) && foreign.text=="fến ");
    r.unfocus(foreign);
    r.settings({{"Output/Mode","Surrounding"}});
    foreign.setText("",0,0); r.focus(foreign);
    r.textKeys(foreign,"zuif");
    CHECK(r.key(foreign,FcitxKey_space) && foreign.text=="zùi ");
    r.unfocus(foreign);
    r.settings({{"Output/Mode","Preedit"},{"Typing/ForeignOnset","False"},{"Typing/Spelling","Off"},{"Typing/Restore","Off"}});
    // Applying configuration loads the dictionary.
    Client dictClient(instance,false,"dictionary-fixture");
    const auto dictPath=std::string(sandbox)+"/word-list.txt";
    const auto dictionaryPage = [&](unsigned index) {
        const auto* browser = engine->getSubConfig("dictionary");
        CHECK(browser);
        RawConfig schema, data;
        browser->dumpDescription(schema);
        browser->save(data);
        CHECK(!data.get("Words"));
        const auto* addUri = schema.valueByPath("DictionaryEditorSettings/AddWord/External");
        CHECK(addUri && *addUri == "fcitx://config/addon/trongdong/dictionary-add");
        const auto* uri = schema.valueByPath(
            "DictionaryEditorSettings/Page/SubConfigPath/" + std::to_string(index));
        CHECK(uri && uri->starts_with("fcitx://config/addon/trongdong/"));
        return uri->substr(std::string_view("fcitx://config/addon/trongdong/").size());
    };
    const auto checkDictionaryWords = [&](std::initializer_list<const char*> expected) {
        const auto* dialog = engine->getSubConfig(dictionaryPage(0));
        CHECK(dialog);
        RawConfig schema, data;
        dialog->dumpDescription(schema);
        dialog->save(data);
        const auto* listType = schema.valueByPath("DictionaryPageSettings/Words/Type");
        CHECK(listType && *listType == "List|String" && !data.get("Entries"));
        unsigned index = 0;
        for (const auto* value : expected) {
            const auto* word = data.valueByPath("Words/" + std::to_string(index++));
            CHECK(word && *word == value);
        }
        CHECK(!data.valueByPath("Words/" + std::to_string(index)));
    };
    r.settings({{"Output/Mode","Preedit"},{"Typing/Spelling","Strict"},{"Typing/Restore","OnCommit"},
                {"Lexicon/CommonDictionary","False"},{"Lexicon/DictionaryPath",dictPath.c_str()}});
    CHECK(!engine->getSubConfig("dictionary"));
    r.focus(dictClient);
    r.textKeys(dictClient,"ddawks ");
    CHECK(dictClient.text=="ddawks ");
    r.unfocus(dictClient);
    r.settings({{"Lexicon/CommonDictionary","True"},{"Lexicon/DictionaryPath",""}});
    checkDictionaryWords({"đắk"});
    r.focus(dictClient);
    r.textKeys(dictClient,"ddawks ");
    CHECK(dictClient.text=="ddawks đắk ");
    r.unfocus(dictClient);

    { std::ofstream file(dictPath); file << "lắk\n"; CHECK(file.good()); }
    r.settings({{"Lexicon/DictionaryPath",dictPath.c_str()}});
    checkDictionaryWords({"lắk"});
    r.focus(dictClient);
    r.textKeys(dictClient,"lawks ");
    CHECK(dictClient.text=="ddawks đắk lắk ");
    r.unfocus(dictClient);
    { std::ofstream file(dictPath); file << "đắk\n"; CHECK(file.good()); }
    r.focus(dictClient);
    r.textKeys(dictClient,"lawks ");
    CHECK(dictClient.text=="ddawks đắk lắk lắk ");
    r.unfocus(dictClient);
    engine->reloadConfig();
    r.focus(dictClient);
    r.textKeys(dictClient,"lawks ddawks ");
    CHECK(dictClient.text=="ddawks đắk lắk lắk lawks đắk ");
    r.unfocus(dictClient);
    CHECK(std::remove(dictPath.c_str())==0);
    engine->reloadConfig();
    r.focus(dictClient);
    r.textKeys(dictClient,"ddawks ");
    CHECK(dictClient.text.ends_with("đắk đắk "));
    r.unfocus(dictClient);
    r.settings({{"Lexicon/CommonDictionary","False"},{"Lexicon/DictionaryPath",""},{"Typing/Spelling","Off"},{"Typing/Restore","Off"}});

    // Edit the bundled list in place in the UI; the bundled file stays unchanged.
    checkDictionaryWords({"đắk"});
    r.settings({{"Lexicon/CommonDictionary","True"},{"Typing/Spelling","Strict"},
                {"Typing/Restore","OnCommit"}});
    RawConfig revisedWords;
    revisedWords.setValueByPath("Words/0", "lă\u0301k");
    revisedWords.setValueByPath("Words/1", "hừm");
    engine->setSubConfig(dictionaryPage(0), revisedWords);
    engine->reloadConfig();
    checkDictionaryWords({"hừm", "lắk"});
    Client editedDict(instance,false,"edited-dictionary");
    r.focus(editedDict);
    r.textKeys(editedDict,"lawks ddawks ");
    CHECK(editedDict.text == "lắk ddawks ");
    r.unfocus(editedDict);
    RawConfig noWords;
    noWords.get("Words", true);
    engine->setSubConfig(dictionaryPage(0), noWords);
    engine->reloadConfig();
    checkDictionaryWords({});
    const auto addTargetPage = dictionaryPage(0);
    const auto* addWordDialog = engine->getSubConfig("dictionary-add");
    CHECK(addWordDialog);
    RawConfig addWordSchema;
    addWordDialog->dumpDescription(addWordSchema);
    CHECK(*addWordSchema.valueByPath("DictionaryAddSettings/Word/Type") == "String");
    RawConfig addWord;
    addWord.setValueByPath("Word", "lă\u0301k");
    engine->setSubConfig("dictionary-add", addWord);
    engine->setSubConfig("dictionary-add", addWord);
    addWord.setValueByPath("Word", "hai từ");
    engine->setSubConfig("dictionary-add", addWord);
    RawConfig refreshedPage;
    engine->getSubConfig(addTargetPage)->save(refreshedPage);
    CHECK(*refreshedPage.valueByPath("Words/0") == "lắk");
    CHECK(!refreshedPage.valueByPath("Words/1"));
    engine->reloadConfig();
    checkDictionaryWords({"lắk"});
    RawConfig restoreDict;
    restoreDict.setValueByPath("RestoreSource", "True");
    engine->setSubConfig("dictionary", restoreDict);
    engine->reloadConfig();
    checkDictionaryWords({"đắk"});
    {
        std::ofstream file(dictPath);
        for (int i = 1000; i < 1250; ++i)
            file << "word" << i << '\n';
        CHECK(file.good());
    }
    r.settings({{"Lexicon/DictionaryPath", dictPath.c_str()}});
    const auto second = dictionaryPage(1);
    RawConfig page;
    const auto* secondDialog = engine->getSubConfig(second);
    CHECK(secondDialog);
    secondDialog->save(page);
    CHECK(page.get("Words")->subItems().size() == 100);
    CHECK(*page.valueByPath("Words/0") == "word1100");
    page.setValueByPath("Words/0", "word1100edited");
    engine->setSubConfig(second, page);
    RawConfig savedPage;
    engine->getSubConfig(second)->save(savedPage);
    CHECK(*savedPage.valueByPath("Words/0") == "word1100edited");
    const auto first = dictionaryPage(0);
    RawConfig firstPage;
    engine->getSubConfig(first)->save(firstPage);
    CHECK(*firstPage.valueByPath("Words/99") == "word1099");
    CHECK(!engine->getSubConfig(second));
    const auto third = dictionaryPage(2);
    RawConfig thirdPage;
    engine->getSubConfig(third)->save(thirdPage);
    CHECK(thirdPage.get("Words")->subItems().size() == 50);
    CHECK(*thirdPage.valueByPath("Words/49") == "word1249");
    CHECK(std::remove(dictPath.c_str()) == 0);
    r.settings({{"Lexicon/DictionaryPath", ""}});
    r.settings({{"Lexicon/CommonDictionary","False"},{"Typing/Spelling","Off"},
                {"Typing/Restore","Off"}});

    // Verify global selection, per-app persistence, switch-at-boundary and real replacements.
    auto *selectVni=ui.lookupAction("trongdong-codec-vni");
    auto *selectGlobal=ui.lookupAction("trongdong-codec-global");
    CHECK(selectVni && selectGlobal);
    Client legacy(instance,true,"legacy-editor"), other(instance,false,"normal-editor");
    r.settings({{"Output/OutputCodec","TCVN3"},{"Output/Mode","Preedit"},
                {"AppProfiles/0/AppId","codec-fixture"},{"AppProfiles/0/Encoding","Unicode"}});
    r.focus(legacy);
    CHECK(codecs->shortText(&legacy)=="Encoding: TCVN3");
    r.textKeys(legacy,"bas"); CHECK(legacy.preedit()=="b¸");
    selectVni->activate(&legacy);
    CHECK(selectVni->isChecked(&legacy));
    CHECK(r.key(legacy,FcitxKey_space) && legacy.text=="b¸ ");
    r.textKeys(legacy,"bas");
    CHECK(r.key(legacy,FcitxKey_space) && legacy.text=="b¸ baù ");
    r.unfocus(legacy);
    engine->reloadConfig();
    r.focus(other);
    CHECK(codecs->shortText(&other)=="Encoding: TCVN3");
    r.textKeys(other,"bas");
    CHECK(r.key(other,FcitxKey_space) && other.text=="b¸ ");
    r.unfocus(other);
    Client profile(instance,false,"codec-fixture");
    r.focus(profile);
    CHECK(codecs->shortText(&profile)=="Encoding: Unicode");
    r.textKeys(profile,"bas");
    CHECK(r.key(profile,FcitxKey_space) && profile.text=="bá ");
    r.unfocus(profile);
    r.settings({{"Output/Mode","Surrounding"}});
    legacy.setText("prefix ",7,7); r.focus(legacy);
    CHECK(selectVni->isChecked(&legacy));
    r.textKeys(legacy,"basf");
    CHECK(legacy.text=="prefix baø" && legacy.preedit().empty() && legacy.deletes==1);
    CHECK(r.key(legacy,FcitxKey_BackSpace) && legacy.text=="prefix baù" && legacy.deletes==2);
    CHECK(r.key(legacy,FcitxKey_space) && legacy.text=="prefix baù ");
    selectGlobal->activate(&legacy);
    CHECK(codecs->shortText(&legacy)=="Encoding: TCVN3");
    r.unfocus(legacy);
    engine->reloadConfig();
    r.focus(legacy); CHECK(codecs->shortText(&legacy)=="Encoding: TCVN3"); r.unfocus(legacy);
    r.settings({{"Output/OutputCodec","NCR Hex"},{"Output/Mode","Preedit"},
                {"AppProfiles/0/AppId","nfd-editor"},{"AppProfiles/0/Encoding","Unicode NFD"}});
    Client entities(instance,true,"ncr-editor"), decomposed(instance,true,"nfd-editor");
    r.focus(entities);
    r.textKeys(entities,"aas"); CHECK(entities.preedit()=="&#x1EA5;");
    CHECK(r.key(entities,FcitxKey_space) && entities.text=="&#x1EA5; ");
    r.unfocus(entities);
    r.settings({{"Output/Mode","Surrounding"}});
    entities.setText("",0,0);
    r.focus(entities);
    r.textKeys(entities,"aas");
    CHECK(entities.text=="&#x1EA5;" && entities.preedit().empty());
    CHECK(r.key(entities,FcitxKey_BackSpace) && entities.text=="&#xE2;");
    r.unfocus(entities);
    r.focus(decomposed);
    CHECK(codecs->shortText(&decomposed)=="Encoding: Unicode NFD");
    decomposed.setText("👋-right", 1, 1);
    r.textKeys(decomposed,"aasf");
    CHECK(decomposed.text=="👋a\u0302\u0300-right" && decomposed.preedit().empty());
    CHECK(r.key(decomposed,FcitxKey_BackSpace));
    CHECK(decomposed.text=="👋a\u0302\u0301-right");
    CHECK(r.key(decomposed,FcitxKey_space));
    CHECK(decomposed.text=="👋a\u0302\u0301 -right");
    r.textKeys(decomposed,"aws");
    CHECK(r.key(decomposed,FcitxKey_Escape));
    CHECK(decomposed.text=="👋a\u0302\u0301 -right");
    r.unfocus(decomposed);
    r.settings({{"Output/OutputCodec","Unicode"},{"Output/Mode","Preedit"}});
    {
        const auto csvPath=std::string(std::getenv("XDG_CONFIG_HOME"))+"/fcitx5/conf/trongdong-apps.csv";
        { std::ofstream file(csvPath); file << "encoding,comment,app_id,mode\nVNI Windows,ignored,profile-editor,Surrounding\n"; CHECK(file.good()); }
        engine->reloadConfig();
        auto csvText=[&] {
            std::ifstream in(csvPath);
            CHECK(in.good());
            return std::string(std::istreambuf_iterator<char>(in),{});
        };
        CHECK(csvText()=="encoding,comment,app_id,mode\nVNI Windows,ignored,profile-editor,Surrounding\n");
        RawConfig savedIni;
        readAsIni(savedIni,"conf/trongdong.conf");
        CHECK(!savedIni.get("AppProfiles"));
        for (const auto key : {"RememberAppMode", "RememberAppCodec", "RememberAppFallback"})
            CHECK(!savedIni.get(key));
        RawConfig description;
        engine->getConfig()->dumpDescription(description);
        for (const auto key : {"RememberAppMode", "RememberAppCodec", "RememberAppFallback"})
            CHECK(!description.get(std::string("Settings/") + key));
        for (const auto& [key, type] :
             {std::pair{"Typing", "Typing$TypingSettings"}, {"Output", "Output$OutputSettings"},
              {"Shortcuts", "Shortcuts$ShortcutsSettings"}, {"Lexicon", "Lexicon$LexiconSettings"}}) {
            const auto field = description.get(std::string("Settings/") + key);
            CHECK(field && field->valueByPath("Type") && *field->valueByPath("Type") == type);
        }
        CHECK(!description.get("Settings/AppProfiles"));
        CHECK(!description.get("Shortcuts$ShortcutsSettings/ToggleKey"));
        RawConfig profilesDescription;
        engine->getSubConfig("app-profiles")->dumpDescription(profilesDescription);
        auto list=profilesDescription.get("AppProfilesSettings/AppProfiles");
        CHECK(list && list->valueByPath("Type") &&
              list->valueByPath("Type")->starts_with("List|"));
        CHECK(list->valueByPath("ListDisplayOption") && *list->valueByPath("ListDisplayOption")=="AppId");
        const auto rowType=list->valueByPath("Type")->substr(5);
        for (const auto key : {"Mode", "Encoding"}) {
            const auto field=profilesDescription.get(rowType+"/"+key);
            CHECK(field && field->valueByPath("Type") && *field->valueByPath("Type")=="Enum");
            CHECK(field->valueByPath("Enum/0") && *field->valueByPath("Enum/0")=="Default");
        }
#if TD_WITH_EBPF
        CHECK(description.valueByPath("Ebpf$EbpfSettings/EbpfKeymap/Enum/1") &&
              *description.valueByPath("Ebpf$EbpfSettings/EbpfKeymap/Enum/1") == "Extended keycodes");
        CHECK(profilesDescription.valueByPath("AppProfiles$Ebpf$EbpfProfile/Keymap/Enum/2") &&
              *profilesDescription.valueByPath("AppProfiles$Ebpf$EbpfProfile/Keymap/Enum/2") == "Extended");
#else
#if TD_WITH_UINPUT
        CHECK(description.valueByPath("Output$OutputSettings/Mode/Enum/2") &&
              *description.valueByPath("Output$OutputSettings/Mode/Enum/2") == "uinput");
#else
        CHECK(!description.valueByPath("Output$OutputSettings/Mode/Enum/2"));
#endif
        CHECK(!description.get("Settings/Ebpf"));
        CHECK(!description.get("Ebpf$EbpfSettings"));
        CHECK(!profilesDescription.get("AppProfiles$Ebpf$EbpfProfile"));
#if TD_WITH_UINPUT
        CHECK(profilesDescription.get(rowType + "/Fallback"));
#else
        CHECK(!profilesDescription.get(rowType + "/Fallback"));
#endif
        for (const auto key : {"Keymap", "Erase"})
            CHECK(!profilesDescription.get(rowType + "/" + key));
        r.settings({{"Output/Mode","Surrounding"}});
        r.settings({{"Output/Mode","eBPF"}});
        RawConfig reduced;
        engine->getConfig()->save(reduced);
        CHECK(reduced.valueByPath("Output/Mode") && *reduced.valueByPath("Output/Mode") == "Preedit");
#endif
        Client profilesClient(instance,true,"profile-editor");
        r.focus(profilesClient);
        CHECK(surround->isChecked(&profilesClient) && selectVni->isChecked(&profilesClient));
        globalMode->activate(&profilesClient);
        CHECK(preedit->isChecked(&profilesClient) && selectVni->isChecked(&profilesClient));
#if TD_WITH_DIRECT
        CHECK(csvText()=="app_id,mode,encoding,fallback\nprofile-editor,,VNI Windows,\n");
#else
        CHECK(csvText()=="app_id,mode,encoding\nprofile-editor,,VNI Windows\n");
#endif
        r.unfocus(profilesClient);
        r.settings({{"AppProfiles/0/AppId","profile-editor"},
                    {"AppProfiles/0/Mode","Surrounding"},
                    {"AppProfiles/0/Encoding","Unicode NFD"}});
#if TD_WITH_DIRECT
        CHECK(csvText()=="app_id,mode,encoding,fallback\nprofile-editor,Surrounding,Unicode NFD,\n");
#else
        CHECK(csvText()=="app_id,mode,encoding\nprofile-editor,Surrounding,Unicode NFD\n");
#endif
        engine->reloadConfig();
        r.focus(profilesClient);
        CHECK(surround->isChecked(&profilesClient));
        CHECK(codecs->shortText(&profilesClient)=="Encoding: Unicode NFD");
        selectGlobal->activate(&profilesClient);
#if TD_WITH_DIRECT
        CHECK(csvText()=="app_id,mode,encoding,fallback\nprofile-editor,Surrounding,,\n");
#else
        CHECK(csvText()=="app_id,mode,encoding\nprofile-editor,Surrounding,\n");
#endif
        r.unfocus(profilesClient);
#if TD_WITH_EBPF
        r.settings({{"Ebpf/EbpfKeymap", "Extended keycodes"}, {"AppProfiles/0/AppId", "profile-editor"},
                    {"AppProfiles/0/Mode", "Surrounding"}, {"AppProfiles/0/Ebpf/Keymap", "Extended"}});
        CHECK(csvText() == "app_id,mode,encoding,fallback,keymap\nprofile-editor,Surrounding,,,Extended\n");
        RawConfig extendedIni;
        readAsIni(extendedIni, "conf/trongdong.conf");
        CHECK(extendedIni.valueByPath("Ebpf/EbpfKeymap") &&
              *extendedIni.valueByPath("Ebpf/EbpfKeymap") == "Extended keycodes");
        engine->reloadConfig();
        RawConfig roundTrip;
        engine->getConfig()->save(roundTrip);
        CHECK(roundTrip.valueByPath("Ebpf/EbpfKeymap") &&
              *roundTrip.valueByPath("Ebpf/EbpfKeymap") == "Extended keycodes");
        CHECK(roundTrip.valueByPath("AppProfiles/0/Ebpf/Keymap") &&
              *roundTrip.valueByPath("AppProfiles/0/Ebpf/Keymap") == "Extended");
        r.settings({{"Ebpf/EbpfKeymap", "Extended keycodes"}});
#endif
        RawConfig cleared;
        cleared.get("AppProfiles",true);
        engine->setSubConfig("app-profiles", cleared);
#if TD_WITH_DIRECT
        CHECK(csvText()=="app_id,mode,encoding,fallback\n");
#else
        CHECK(csvText()=="app_id,mode,encoding\n");
#endif
        engine->reloadConfig();
        r.focus(profilesClient);
        CHECK(preedit->isChecked(&profilesClient));
        CHECK(codecs->shortText(&profilesClient)=="Encoding: Unicode");
        r.unfocus(profilesClient);
    }
#if TD_WITH_EBPF
    {
        Client global(instance, true, "fallback-global"), overrideApp(instance, true, "fallback-override");
        r.settings({{"Output/Mode", "eBPF"}, {"Ebpf/DefaultFallback", "Passthrough"}, {"AppProfiles/0/AppId", "fallback-override"}, {"AppProfiles/0/Ebpf/Fallback", "Surrounding"}});
        engine->reloadConfig();
        r.focus(global);
        CHECK(!r.key(global, FcitxKey_a) && !r.key(global, FcitxKey_BackSpace) && !r.key(global, FcitxKey_space));
        CHECK(global.text.empty() && global.preedit().empty());
        r.unfocus(global);
        r.focus(overrideApp);
        CHECK(mode->shortText(&overrideApp) == "Mode: eBPF → Surrounding");
        r.textKeys(overrideApp, "as");
        CHECK(overrideApp.text == "á" && overrideApp.preedit().empty() && overrideApp.deletes == 1);
        r.unfocus(overrideApp);

        r.settings({{"AppProfiles/0/AppId", "fallback-override"}, {"AppProfiles/0/Ebpf/Fallback", "Default"}});
        r.focus(overrideApp);
        CHECK(!r.key(overrideApp, FcitxKey_a));
        r.unfocus(overrideApp);

        r.settings({{"Ebpf/DefaultFallback", "Preedit"}});
        r.focus(global);
        r.textKeys(global, "as");
        CHECK(global.preedit() == "as" && global.text.empty());
        r.unfocus(global);
        r.settings({{"Output/Mode", "Preedit"}});
    }
#endif
#if TD_WITH_UINPUT
    if (discover) {
        auto& manager = instance.inputMethodManager();
        auto group = manager.currentGroup();
        const auto defaultLayout = group.defaultLayout();
        if (std::ranges::find(group.inputMethodList(), "trongdong",
                              &InputMethodGroupItem::name) == group.inputMethodList().end()) {
            group.inputMethodList().emplace_back("trongdong");
            manager.setGroup(std::move(group));
        }
        CHECK(addon->call<IAddon::setInputLayout>(std::string("us")));
        CHECK(addon->call<IAddon::inputLayout>() == "us");
        CHECK(manager.currentGroup().defaultLayout() == defaultLayout);
        CHECK(!addon->call<IAddon::setInputLayout>(std::string("invalid/not-xkb")));
        CHECK(addon->call<IAddon::inputLayout>() == "us");
        CHECK(addon->call<IAddon::setInputLayout>(std::string{}));
        CHECK(addon->call<IAddon::inputLayout>().empty());
        CHECK(manager.currentGroup().defaultLayout() == defaultLayout);
    }
#endif
    std::cout << "Fcitx5 entry point: UTF-8, maps, focus, buffer, native mode chooser, hotkey and strict mode routing passed\n";
}
