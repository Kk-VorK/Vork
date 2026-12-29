#include "runner.hpp"
#include "test_temp.hpp"

#include "vork/fs/acl.hpp"
#include "vork/fs/config.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifndef _WIN32
#include "test_process.hpp"
#endif

#ifndef VORK_BIN_VORK_CLI
#define VORK_BIN_VORK_CLI "vork-cli"
#endif

using namespace vork;
using namespace vork::fs;
using vork::tests::TempDir;

namespace {

void writeText(const std::filesystem::path& path, std::string_view text) {
    std::ofstream out(path, std::ios::binary);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

} // namespace

VORK_TEST("config/seal_roundtrip_header_and_permissions") {
    TempDir tmp("config_roundtrip");
    ConfigDocument doc;
    doc.kind = ConfigKind::Acl;
    doc.text = "# sealed ACL\n1000 = prod:rw, staging:ro\n";

    std::vector<uint8_t> raw;
    std::string error;
    REQUIRE(ConfigFile::seal(doc, raw, &error));
    CHECK(error.empty());
    REQUIRE(raw.size() >= CFG_HEADER_SIZE);
    CHECK(std::memcmp(raw.data(), "VORCFG01", 8) == 0);
    CHECK(ConfigFile::isSealed(raw));

    uint16_t version = 0;
    uint16_t flags = 0;
    uint32_t payload_len = 0;
    std::memcpy(&version, raw.data() + 8, sizeof(version));
    std::memcpy(&flags, raw.data() + 10, sizeof(flags));
    std::memcpy(&payload_len, raw.data() + 12, sizeof(payload_len));
    CHECK(version == CFG_FORMAT_VERSION);
    CHECK(flags == CFG_FLAG_STREAM_SEALED);
    CHECK(payload_len == raw.size() - CFG_HEADER_SIZE);
    const std::string raw_text(reinterpret_cast<const char*>(raw.data()), raw.size());
    CHECK(raw_text.find("prod:rw") == std::string::npos);

    ConfigDocument decoded;
    REQUIRE(ConfigFile::unseal(raw, decoded, &error));
    CHECK(decoded.kind == ConfigKind::Acl);
    CHECK(decoded.text == doc.text);

    const auto path = tmp("acl.x");
    REQUIRE(ConfigFile::writeFile(path, doc, &error));
    CHECK(std::filesystem::exists(path));
    CHECK(std::filesystem::file_size(path) == raw.size());

#if !defined(_WIN32)
    const auto perms = std::filesystem::status(path).permissions();
    constexpr auto owner_rw =
        std::filesystem::perms::owner_read | std::filesystem::perms::owner_write;
    CHECK((perms & owner_rw) == owner_rw);
    CHECK((perms & (std::filesystem::perms::group_all |
                    std::filesystem::perms::others_all)) == std::filesystem::perms::none);
#endif

    ConfigDocument from_file;
    REQUIRE(ConfigFile::readDocument(path, from_file, &error));
    CHECK(from_file.kind == ConfigKind::Acl);
    CHECK(from_file.text == doc.text);
}

VORK_TEST("config/rejects_corruption_and_invalid_header") {
    ConfigDocument doc;
    doc.kind = ConfigKind::Token;
    doc.text = "VORK_HTTP_TOKEN=0123456789abcdef0123456789abcdef\n";

    std::vector<uint8_t> raw;
    REQUIRE(ConfigFile::seal(doc, raw));
    ConfigDocument out;
    std::string error;

    CHECK(!ConfigFile::unseal(std::span<const uint8_t>(raw.data(), 10), out, &error));
    CHECK(!error.empty());

    auto mutated = raw;
    mutated[0] ^= 0x01;
    CHECK(!ConfigFile::unseal(mutated, out, &error));

    mutated = raw;
    mutated[8] = 2; // unsupported version
    CHECK(!ConfigFile::unseal(mutated, out, &error));

    mutated = raw;
    mutated[10] = 0x03; // reserved flag bit
    CHECK(!ConfigFile::unseal(mutated, out, &error));

    mutated = raw;
    mutated[12] ^= 0x01; // payload length mismatch
    CHECK(!ConfigFile::unseal(mutated, out, &error));

    mutated = raw;
    mutated.back() ^= 0xFF; // payload checksum mismatch
    CHECK(!ConfigFile::unseal(mutated, out, &error));

    mutated = raw;
    mutated[24] ^= 0xFF; // stored checksum mismatch
    CHECK(!ConfigFile::unseal(mutated, out, &error));

    mutated = raw;
    mutated.push_back(0x00); // trailing byte
    CHECK(!ConfigFile::unseal(mutated, out, &error));

    CHECK(ConfigFile::unseal(raw, out, &error));
    CHECK(out.text == doc.text);
}

VORK_TEST("config/load_text_auto_plain_and_sealed") {
    TempDir tmp("config_auto");
    const auto plain_path = tmp("token.conf");
    const std::string plain_text = "VORK_REDIS_TOKEN=0123456789abcdef0123456789abcdef\n";
    writeText(plain_path, plain_text);

    std::string loaded;
    bool was_sealed = true;
    REQUIRE(ConfigFile::loadTextAuto(plain_path, loaded, &was_sealed));
    CHECK(!was_sealed);
    CHECK(loaded == plain_text);

    ConfigDocument doc;
    doc.kind = ConfigKind::Token;
    doc.text = plain_text;
    const auto sealed_path = tmp("token.x");
    REQUIRE(ConfigFile::writeFile(sealed_path, doc));

    loaded.clear();
    was_sealed = false;
    REQUIRE(ConfigFile::loadTextAuto(sealed_path, loaded, &was_sealed));
    CHECK(was_sealed);
    CHECK(loaded == plain_text);

    // Invalid sealed data fails closed instead of falling back to plain text.
    std::vector<uint8_t> bad;
    REQUIRE(ConfigFile::seal(doc, bad));
    bad.back() ^= 0xFF;
    writeText(tmp("bad.x"), std::string(reinterpret_cast<const char*>(bad.data()), bad.size()));
    CHECK(!ConfigFile::loadTextAuto(tmp("bad.x"), loaded, &was_sealed));

    CHECK(!ConfigFile::loadTextAuto(tmp("missing.x"), loaded));
}

VORK_TEST("config/token_acl_parse_authorize_and_load") {
    const std::string rw_tok(40, 'a');
    const std::string ro_tok(40, 'b');
    const std::string wild_tok(40, 'c');
    const std::string text =
        "# token rules\n"
        + rw_tok + ":prod:rw\n"
        + ro_tok + ":prod:ro\n"
        + wild_tok + ":*:r\n"
        + "not-a-token-rule\n";
    std::size_t skipped = 0;
    auto acl = TokenAcl::parseText(text, "unit", &skipped);
    REQUIRE(acl.has_value());
    CHECK(skipped == 1);
    CHECK(acl->entryCount() == 3);

    auto d = acl->authorize(rw_tok, "prod");
    CHECK(d.token_valid);
    CHECK(d.vault_allowed);
    CHECK(d.can_write);
    CHECK(!acl->authorize(rw_tok, "other").vault_allowed);

    d = acl->authorize(ro_tok, "prod");
    CHECK(d.token_valid);
    CHECK(d.vault_allowed);
    CHECK(!d.can_write);

    d = acl->authorize(wild_tok, "any_vault");
    CHECK(d.token_valid);
    CHECK(d.vault_allowed);
    CHECK(!d.can_write);

    d = acl->authorize(std::string(40, 'z'), "prod");
    CHECK(!d.token_valid);
    CHECK(!d.vault_allowed);

    TempDir tmp("token_acl");
    ConfigDocument doc;
    doc.kind = ConfigKind::Acl;
    doc.text = rw_tok + ":prod:rw\n";
    const auto acl_path = tmp("acl.x");
    REQUIRE(ConfigFile::writeFile(acl_path, doc));
    std::string error;
    auto loaded = TokenAcl::loadFile(acl_path.string(), &error);
    REQUIRE(loaded.has_value());
    CHECK(loaded->authorize(rw_tok, "prod").can_write);

    // A sealed document with the wrong kind is rejected.
    ConfigDocument token_doc;
    token_doc.kind = ConfigKind::Token;
    token_doc.text = rw_tok + ":prod:rw\n";
    const auto wrong_kind = tmp("wrong.x");
    REQUIRE(ConfigFile::writeFile(wrong_kind, token_doc));
    CHECK(!TokenAcl::loadFile(wrong_kind.string(), &error));

    // Corrupted VORCFG01 fails closed.
    std::vector<uint8_t> raw;
    REQUIRE(ConfigFile::seal(doc, raw));
    raw.back() ^= 0xFF;
    writeText(tmp("bad.x"), std::string(reinterpret_cast<const char*>(raw.data()), raw.size()));
    CHECK(!TokenAcl::loadFile(tmp("bad.x").string(), &error));
}

#if !defined(_WIN32)
VORK_TEST("config/cli_compile_show_and_busybox") {
    TempDir tmp("config_cli");
    const std::string text = "# acl\n1000 = prod:rw\n";
    const auto input = tmp("acl.conf");
    writeText(input, text);

    auto res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "config", "compile", input.string()});
    CHECK(res.code == 0);
    const auto default_out = tmp("acl.x"); // .conf replaced with .x
    REQUIRE(std::filesystem::exists(default_out));
    CHECK(ConfigFile::isSealed([&] {
        std::vector<uint8_t> bytes;
        CHECK(platform::read_file(default_out, bytes));
        return bytes;
    }()));

    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "config", "show", default_out.string()});
    CHECK(res.code == 0);
    CHECK(res.text == text);

    const auto explicit_out = tmp("custom.x");
    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "config", "compile", input.string(),
                                     "-o", explicit_out.string(), "--kind", "acl"});
    CHECK(res.code == 0);
    REQUIRE(std::filesystem::exists(explicit_out));

    ConfigDocument doc;
    REQUIRE(ConfigFile::readDocument(explicit_out, doc));
    CHECK(doc.kind == ConfigKind::Acl);
    CHECK(doc.text == text);

    const auto symlink = tmp("k-config");
    std::filesystem::create_symlink(std::filesystem::path(VORK_BIN_VORK_CLI), symlink);
    res = vork::tests::Process::run({symlink.string(), "show", explicit_out.string()});
    CHECK(res.code == 0);
    CHECK(res.text == text);

    res = vork::tests::Process::run({VORK_BIN_VORK_CLI, "config", "show", tmp("missing.x").string()});
    CHECK(res.code == 1);
}
#endif
