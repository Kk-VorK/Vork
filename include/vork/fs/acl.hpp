#pragma once

#include "../core/vor.hpp"
#include "../ipc/protocol.hpp"
#include "config.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vork::fs {

// ----------------------------------------------------------------------------
// Token ACL used by vork-http (and shareable with other HTTP/policy fronts).
//
// Text lines use the format:
//   <bearer-token>:<vault-pattern>:<rw|r|ro>
//
// Blank lines and lines starting with '#' are ignored. The vault pattern is
// either an exact vault name or a wildcard pattern using '*' (notably "*" for
// all vaults); '*' may also appear as a prefix/suffix/substring glob. Multiple
// rules for the same token are merged (write access wins over read-only).
//
// ACL files may be sealed VORCFG01 artifacts (kind == Acl) or legacy plain
// text. Sealed files are unsealed exclusively through ConfigFile so the
// header, checksum and payload validation stay shared with the rest of Vork.
// ----------------------------------------------------------------------------
class TokenAcl {
public:
    enum class Access : uint8_t {
        None  = 0,
        Read  = 1u << 0,
        Write = 1u << 1
    };

    struct Rule {
        std::string token;
        std::string vault_pattern;
        uint8_t access{static_cast<uint8_t>(Access::Read)};
    };

    struct Decision {
        bool token_valid{false};
        bool vault_allowed{false};
        bool can_write{false};
    };

private:
    std::vector<Rule> rules_;

    static bool constantTimeEquals(std::string_view a, std::string_view b) noexcept {
        if (a.empty() || b.empty()) return false;
        volatile uint8_t diff = (a.size() == b.size()) ? 0 : 1;
        const std::size_t max_len = std::max(a.size(), b.size());
        for (std::size_t i = 0; i < max_len; ++i) {
            const uint8_t ca = (i < a.size()) ? static_cast<uint8_t>(a[i]) : 0;
            const uint8_t cb = (i < b.size()) ? static_cast<uint8_t>(b[i]) : 0;
            diff |= static_cast<uint8_t>(ca ^ cb);
        }
        return diff == 0;
    }

    static std::string_view trim(std::string_view sv) noexcept {
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
            sv.remove_prefix(1);
        }
        while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
            sv.remove_suffix(1);
        }
        return sv;
    }

    static bool parseMode(std::string_view mode, uint8_t& access) noexcept {
        if (mode == "rw" || mode == "write" || mode == "readwrite" || mode == "*") {
            access = static_cast<uint8_t>(static_cast<uint8_t>(Access::Read) | static_cast<uint8_t>(Access::Write));
            return true;
        }
        if (mode == "r" || mode == "ro" || mode == "read" || mode == "readonly") {
            access = static_cast<uint8_t>(Access::Read);
            return true;
        }
        return false;
    }

    static bool validVaultPattern(std::string_view pattern) noexcept {
        if (pattern.empty() || pattern.size() > ipc::MAX_VAULT_NAME_LEN) return false;
        for (unsigned char c : pattern) {
            if (c == '*' || c == '?') continue;
            if (!(std::isalnum(c) || c == '_' || c == '-')) return false;
        }
        return true;
    }

    static bool vaultMatches(std::string_view pattern, std::string_view vault) noexcept {
        if (pattern == "*") return true;
        std::size_t p = 0;
        std::size_t v = 0;
        std::size_t star = std::string_view::npos;
        std::size_t retry_v = 0;
        while (v < vault.size()) {
            if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == vault[v])) {
                ++p;
                ++v;
            } else if (p < pattern.size() && pattern[p] == '*') {
                star = p++;
                retry_v = v;
            } else if (star != std::string_view::npos) {
                p = star + 1;
                v = ++retry_v;
            } else {
                return false;
            }
        }
        while (p < pattern.size() && pattern[p] == '*') ++p;
        return p == pattern.size();
    }

public:
    [[nodiscard]] bool empty() const noexcept { return rules_.empty(); }
    [[nodiscard]] std::size_t entryCount() const noexcept { return rules_.size(); }

    [[nodiscard]] const std::vector<Rule>& rules() const noexcept { return rules_; }

    static std::optional<TokenAcl> parseText(std::string_view text,
                                             std::string source = "<acl>",
                                             std::size_t* skipped = nullptr) {
        TokenAcl acl;
        std::string_view remaining = text;
        std::size_t line_number = 0;
        std::size_t skipped_lines = 0;
        while (!remaining.empty() || line_number == 0) {
            ++line_number;
            const auto nl = remaining.find('\n');
            std::string_view line = (nl == std::string_view::npos)
                                        ? remaining
                                        : remaining.substr(0, nl);
            if (nl == std::string_view::npos) {
                remaining = {};
            } else {
                remaining = remaining.substr(nl + 1);
            }
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            line = trim(line);
            if (line.empty() || line.front() == '#') {
                if (remaining.empty()) break;
                continue;
            }

            const auto last_colon = line.rfind(':');
            const auto prev_colon = (last_colon == std::string_view::npos || last_colon == 0)
                                        ? std::string_view::npos
                                        : line.rfind(':', last_colon - 1);
            if (last_colon == std::string_view::npos || prev_colon == std::string_view::npos) {
                // Lines using the UID-based vorkd grammar are skipped so a shared
                // ACL artifact can carry both identity and token rules.
                std::cerr << "[acl] " << source << ":" << line_number
                          << " -> ignored invalid token ACL line\n";
                ++skipped_lines;
                if (remaining.empty()) break;
                continue;
            }

            const std::string_view token = trim(line.substr(0, prev_colon));
            const std::string_view pattern = trim(line.substr(prev_colon + 1,
                                                             last_colon - prev_colon - 1));
            const std::string_view mode = trim(line.substr(last_colon + 1));
            uint8_t access = 0;
            if (token.empty() || !validVaultPattern(pattern) || !parseMode(mode, access)) {
                std::cerr << "[acl] " << source << ":" << line_number
                          << " -> ignored invalid token ACL entry\n";
                ++skipped_lines;
                if (remaining.empty()) break;
                continue;
            }

            bool merged = false;
            for (auto& rule : acl.rules_) {
                if (rule.token == token && rule.vault_pattern == pattern) {
                    rule.access = static_cast<uint8_t>(rule.access | access);
                    merged = true;
                    break;
                }
            }
            if (!merged) {
                acl.rules_.push_back(Rule{std::string(token), std::string(pattern), access});
            }
            if (remaining.empty()) break;
        }
        if (skipped) *skipped = skipped_lines;
        return acl;
    }

    [[nodiscard]] static std::optional<TokenAcl> loadFile(const std::string& path,
                                                          std::string* error = nullptr,
                                                          std::size_t* skipped = nullptr) {
        ConfigDocument doc;
        bool sealed = false;
        std::string load_error;
        if (!ConfigFile::loadDocumentAuto(path, doc, &sealed, &load_error)) {
            if (error) *error = load_error;
            return std::nullopt;
        }
        if (sealed && doc.kind != ConfigKind::Acl) {
            if (error) *error = "VORCFG01 file kind is not acl";
            security::secureZeroRAM(doc.text.data(), doc.text.size());
            return std::nullopt;
        }
        auto acl = parseText(doc.text, path, skipped);
        security::secureZeroRAM(doc.text.data(), doc.text.size());
        return acl;
    }

    [[nodiscard]] bool tokenValid(std::string_view token) const noexcept {
        if (token.empty()) return false;
        bool valid = false;
        for (const auto& rule : rules_) {
            valid = valid || constantTimeEquals(token, rule.token);
        }
        return valid;
    }

    [[nodiscard]] Decision authorize(std::string_view token,
                                     std::string_view vault) const noexcept {
        Decision decision;
        for (const auto& rule : rules_) {
            const bool token_match = constantTimeEquals(token, rule.token);
            const bool vault_match = token_match && vaultMatches(rule.vault_pattern, vault);
            decision.token_valid = decision.token_valid || token_match;
            decision.vault_allowed = decision.vault_allowed || vault_match;
            const bool write_bit = (rule.access & static_cast<uint8_t>(Access::Write)) != 0;
            decision.can_write = decision.can_write || (vault_match && write_bit);
        }
        return decision;
    }
};

} // namespace vork::fs
