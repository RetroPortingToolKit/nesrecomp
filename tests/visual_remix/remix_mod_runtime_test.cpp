// The whole route a player takes, through the real mod runtime
// (runner/src/mod_runtime.cpp): a data-only package on disk, its feature
// enabled in the Mods selection, commit, plugin activation.
//
//   RRMX_TEST_WITH_ADAPTER=1  the adapter and the public sample core are linked:
//       installed but disabled = nothing; enabled = active; an online session
//       leaves it out; disabled again = inactive; a pack for another game
//       fails closed.
//   RRMX_TEST_WITH_ADAPTER=0  an executable built without the adapter: an
//       enabled remix package is refused at commit, never silently ignored.
#include "mod_runtime.h"

#if RRMX_TEST_WITH_ADAPTER
#include "cyc_remix.h"
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            ++g_failures;                                                        \
            std::cout << "FAIL " << __LINE__ << ": " #cond << std::endl;         \
        }                                                                        \
    } while (0)

const char* kStderrFile = "visual_remix_mods_stderr_" RRMX_TEST_NAME ".txt";
std::string stderr_text() {
    std::fflush(stderr);
    std::ifstream in(kStderrFile, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
size_t count_of(const std::string& text, const std::string& what) {
    size_t n = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
    return n;
}

constexpr char kGameId[] = "example-game-us";
constexpr char kCrc[] = "00000000";
constexpr char kPlugin[] = "nesrecomp.visual_remix";

bool write_text(const fs::path& path, const std::string& text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
    return static_cast<bool>(file);
}

// A data-only Visual Remix package: a manifest and remix.json, nothing else.
void install_package(const fs::path& mods, const std::string& id, const std::string& remix_json) {
    const fs::path package = mods / "packages" / id / "1.0.0";
    std::error_code ec;
    fs::create_directories(package, ec);
    CHECK(!ec);
    CHECK(write_text(package / "manifest.toml",
        "format_version = 1\n"
        "id = \"" + id + "\"\n"
        "version = \"1.0.0\"\n"
        "name = \"Example Remix\"\n"
        "author = \"nesrecomp\"\n"
        "description = \"Data-only Visual Remix package.\"\n"
        "license = \"MIT\"\n"
        "resolver = \"declarative\"\n"
        "save_compatibility = \"stock\"\n\n"
        "[[target]]\n"
        "game_id = \"" + std::string(kGameId) + "\"\n"
        "rom_crc32 = \"" + std::string(kCrc) + "\"\n\n"
        "[[feature]]\n"
        "id = \"visual-remix\"\n"
        "name = \"Visual Remix\"\n"
        "description = \"Applies the data-only visual remix pack for this game.\"\n"
        "group = \"Display\"\n"
        "default_enabled = false\n\n"
        "[[plugin]]\n"
        "feature = \"visual-remix\"\n"
        "id = \"" + std::string(kPlugin) + "\"\n"));
    CHECK(write_text(package / "remix.json", remix_json));
}

bool write_state(const fs::path& mods, const std::string& id, bool enabled) {
    return write_text(mods / "state.toml",
        "format_version = 1\n\n"
        "[[package]]\n"
        "id = \"" + id + "\"\n"
        "version = \"1.0.0\"\n\n"
        "[[feature]]\n"
        "package_id = \"" + id + "\"\n"
        "id = \"visual-remix\"\n"
        "enabled = " + std::string(enabled ? "true\n" : "false\n"));
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

}  // namespace

int main() {
    if (!std::freopen(kStderrFile, "w", stderr)) return 2;
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const fs::path sandbox = fs::absolute("visual-remix-mods-" RRMX_TEST_NAME "-" + std::to_string(nonce));
    const fs::path mods = sandbox / "mods";
    const std::string sample = read_text(fs::path(RRMX_TEST_EXAMPLES_DIR) / "sample-remix-pack" / "remix.json");
    CHECK(!sample.empty());
    install_package(mods, "example.remix", sample);
    std::string error;

#if !RRMX_TEST_WITH_ADAPTER
    // Installed but not enabled: an ordinary launch.
    CHECK(write_state(mods, "example.remix", false));
    CHECK(NESRecomp::mod_runtime_initialize(mods, kGameId, kCrc, &error));
    CHECK(NESRecomp::mod_runtime_commit({}, &error));
    CHECK(stderr_text().empty());
    // Enabled: this executable has no such plugin, so PLAY is refused with the
    // reason. The package is not silently ignored.
    CHECK(write_state(mods, "example.remix", true));
    CHECK(NESRecomp::mod_runtime_initialize(mods, kGameId, kCrc, &error));
    CHECK(!NESRecomp::mod_runtime_commit({}, &error));
    CHECK(!error.empty());
    const std::string log = stderr_text();
    CHECK(count_of(log, "The executable does not provide this trusted plugin.") == 1);
    CHECK(count_of(log, std::string("plugin:") + kPlugin) == 1);
    char id[64] = "", root[1024] = "";
    CHECK(!nes_mod_committed_plugin_package(kPlugin, id, sizeof(id), root, sizeof(root)));
#else
    static std::uint32_t picture[256 * 240];
    for (size_t i = 0; i < sizeof(picture) / sizeof(picture[0]); ++i)
        picture[i] = 0xFF000000u | std::uint32_t(i * 5u);
    int w = 0, h = 0;
    char id[64] = "", root[1024] = "";

    // Installed but not enabled (the default): nothing happens at all.
    CHECK(write_state(mods, "example.remix", false));
    CHECK(NESRecomp::mod_runtime_initialize(mods, kGameId, kCrc, &error));
    CHECK(NESRecomp::mod_runtime_commit({}, &error));
    NESRecomp::mod_runtime_activate_plugins();
    CHECK(!cyc_remix_active());
    CHECK(cyc_remix_process(picture, 256, 240, false, &w, &h) == nullptr);
    CHECK(!nes_mod_committed_plugin_package(kPlugin, id, sizeof(id), root, sizeof(root)));
    CHECK(stderr_text().empty());

    // Enabled: activates from the committed package's own folder.
    CHECK(write_state(mods, "example.remix", true));
    CHECK(NESRecomp::mod_runtime_initialize(mods, kGameId, kCrc, &error));
    CHECK(NESRecomp::mod_runtime_commit({}, &error));
    NESRecomp::mod_runtime_activate_plugins();
    CHECK(cyc_remix_active());
    CHECK(nes_mod_committed_plugin_package(kPlugin, id, sizeof(id), root, sizeof(root)));
    CHECK(std::string(id) == "example.remix");
    CHECK(fs::exists(fs::path(root) / "remix.json"));
    char tiny[4];
    CHECK(!nes_mod_committed_plugin_package(kPlugin, tiny, sizeof(tiny), root, sizeof(root)));
    CHECK(!nes_mod_committed_plugin_package(kPlugin, id, sizeof(id), tiny, sizeof(tiny)));
    CHECK(!nes_mod_committed_plugin_package("nesrecomp.other", id, sizeof(id), root, sizeof(root)));
    CHECK(!nes_mod_committed_plugin_package(nullptr, id, sizeof(id), root, sizeof(root)));
    CHECK(cyc_remix_process(picture, 256, 240, false, &w, &h) != nullptr);
    CHECK(w == 512 && h == 480);              // the sample pack asks for hd_scale 2
    // Activating again (the in-game Mods menu) starts over and ends the same.
    NESRecomp::mod_runtime_activate_plugins();
    CHECK(cyc_remix_active());
    CHECK(stderr_text().empty());

    // An online session: the feature is left out for the session on every
    // peer, the match is not refused, and the player's selection is kept.
    CHECK(nes_mod_runtime_commit_netplay_c(nullptr));
    NESRecomp::mod_runtime_activate_plugins();
    CHECK(!cyc_remix_active());
    CHECK(cyc_remix_process(picture, 256, 240, false, &w, &h) == nullptr);
    CHECK(std::string(nes_mod_runtime_left_out_c()).find("Visual Remix") != std::string::npos);
    CHECK(!nes_mod_committed_plugin_package(kPlugin, id, sizeof(id), root, sizeof(root)));
    char set[256] = "";
    nes_mod_runtime_effective_set_c(set, sizeof(set));
    CHECK(std::string(set) == "(none)\n");    // what the peers compare carries no remix
    CHECK(count_of(stderr_text(), "[nes_remix]") == 0);
    nes_mod_runtime_end_temporary_c();
    CHECK(nes_mod_feature_selected("example.remix", "visual-remix"));
    CHECK(NESRecomp::mod_runtime_commit({}, &error));
    NESRecomp::mod_runtime_activate_plugins();
    CHECK(cyc_remix_active());

    // Disabled again: the reset callback ends it and nothing re-activates.
    CHECK(write_state(mods, "example.remix", false));
    CHECK(NESRecomp::mod_runtime_initialize(mods, kGameId, kCrc, &error));
    CHECK(NESRecomp::mod_runtime_commit({}, &error));
    NESRecomp::mod_runtime_activate_plugins();
    CHECK(!cyc_remix_active());
    CHECK(cyc_remix_process(picture, 256, 240, false, &w, &h) == nullptr);
    CHECK(count_of(stderr_text(), "[nes_remix]") == 0);

    // A pack whose remix.json names another game passes the manifest's target
    // check and is refused by the core: one line, and the game still starts.
    std::string other = sample;
    const std::string wanted = std::string("\"") + kGameId + "\"";
    const size_t at = other.find(wanted);
    CHECK(at != std::string::npos);
    if (at != std::string::npos) other.replace(at, wanted.size(), "\"another-game\"");
    install_package(mods, "example.other", other);
    CHECK(write_state(mods, "example.other", true));
    CHECK(NESRecomp::mod_runtime_initialize(mods, kGameId, kCrc, &error));
    CHECK(NESRecomp::mod_runtime_commit({}, &error));
    NESRecomp::mod_runtime_activate_plugins();
    CHECK(!cyc_remix_active());
    CHECK(count_of(stderr_text(), "[nes_remix] package disabled: ") == 1);
    CHECK(count_of(stderr_text(), "[nes_remix]") == 1);
    cyc_remix_shutdown();
#endif

    // Exactly the directory created above.
    std::error_code ec;
    fs::remove_all(sandbox, ec);
    std::fflush(stderr);
    if (g_failures) {
        std::cout << g_failures << " check(s) failed" << std::endl;
        return 1;
    }
    std::cout << "visual_remix_mods (" RRMX_TEST_NAME "): OK" << std::endl;
    return 0;
}
