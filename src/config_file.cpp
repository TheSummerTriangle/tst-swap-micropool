// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#include "tst/micropool/config_file.hpp"

#include "yyjson.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace tst::micropool {
namespace {

constexpr std::size_t kMaxConfigBytes = 1024 * 1024;

std::string quote(std::string_view text) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('"');
    for (const char raw : text) {
        const auto c = static_cast<unsigned char>(raw);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7f) {
                out += "\\u00";
                out.push_back(digits[c >> 4]);
                out.push_back(digits[c & 0x0f]);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
    return out;
}

bool read_bounded_file(const std::string& path, std::string& out, std::string& error) {
    if (path.empty() || path.size() > 4096) {
        error = "configuration path must be bounded and nonempty";
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "cannot open configuration file: " + path;
        return false;
    }
    out.clear();
    char buffer[4096];
    while (input) {
        input.read(buffer, sizeof(buffer));
        const auto count = input.gcount();
        if (count > 0) {
            if (out.size() + static_cast<std::size_t>(count) > kMaxConfigBytes) {
                error = "configuration file exceeds 1 MiB";
                return false;
            }
            out.append(buffer, static_cast<std::size_t>(count));
        }
    }
    return true;
}

struct Reader {
    std::string& error;
    bool ok = true;

    yyjson_val* get(yyjson_val* object, const char* key) const {
        return object && yyjson_is_obj(object) ? yyjson_obj_get(object, key) : nullptr;
    }

    void fail(std::string message) {
        if (ok) error = std::move(message);
        ok = false;
    }

    std::string string(yyjson_val* object, const char* key, std::string fallback,
                       bool required = false) {
        yyjson_val* value = get(object, key);
        if (!value) {
            if (required) fail(std::string("missing string field: ") + key);
            return fallback;
        }
        if (!yyjson_is_str(value)) {
            fail(std::string("expected string field: ") + key);
            return fallback;
        }
        const char* data = yyjson_get_str(value);
        std::string text = data ? std::string(data) : std::string{};
        if (text.size() > 4096) {
            fail(std::string("string field too long: ") + key);
            return fallback;
        }
        return text;
    }

    std::uint64_t u64(yyjson_val* object, const char* key, std::uint64_t fallback,
                      bool required = false) {
        yyjson_val* value = get(object, key);
        if (!value) {
            if (required) fail(std::string("missing integer field: ") + key);
            return fallback;
        }
        if (!yyjson_is_int(value)) {
            fail(std::string("expected integer field: ") + key);
            return fallback;
        }
        return yyjson_get_uint(value);
    }

    bool boolean(yyjson_val* object, const char* key, bool fallback) {
        yyjson_val* value = get(object, key);
        if (!value) return fallback;
        if (!yyjson_is_bool(value)) {
            fail(std::string("expected boolean field: ") + key);
            return fallback;
        }
        return yyjson_get_bool(value);
    }
};

bool is_allowed_key(std::string_view key) {
    static constexpr std::string_view keys[] = {
        "schema_version", "mode", "bind_address", "port", "fixture_dir",
        "fixture_height", "nonce_epoch", "nonce_first_sequence",
        "max_connections", "max_authenticated_sessions", "mock_rpc_host",
        "mock_rpc_port", "mock_rpc_wallet_address", "daemon_rpc_host",
        "daemon_rpc_port", "daemon_wallet_address", "daemon_expected_nettype",
        "daemon_single_node", "allow_private_lan", "live_submit_blocks",
        "mock_submit_blocks",
        "mock_submission_expected_block_hash", "volatile_mock_submission",
        "persistence_enabled", "persistence_database_path",
        "persistence_database_mode", "log_level", "telemetry_snapshot_path",
        "telemetry_snapshot_interval_ms",
    };
    for (const auto candidate : keys)
        if (candidate == key) return true;
    return false;
}

} // namespace

std::string redacted_value(bool present) {
    return present ? "<redacted>" : "<unset>";
}

bool load_server_config_file(const std::string& path, ServerConfig& config,
                             std::string& error) {
    error.clear();
    std::string text;
    if (!read_bounded_file(path, text, error)) return false;
    yyjson_doc* doc = yyjson_read(text.data(), text.size(), 0);
    if (!doc) {
        error = "invalid configuration JSON: " + path;
        return false;
    }
    yyjson_val* root = yyjson_doc_get_root(doc);
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        error = "configuration JSON root must be an object";
        return false;
    }
    yyjson_obj_iter iter;
    yyjson_obj_iter_init(root, &iter);
    while (yyjson_val* key = yyjson_obj_iter_next(&iter)) {
        const char* name = yyjson_get_str(key);
        if (!name || !is_allowed_key(name)) {
            const std::string field_name(name ? name : "<invalid>");
            yyjson_doc_free(doc);
            error = "unknown configuration field: " + field_name;
            return false;
        }
    }
    Reader r{error};
    const auto schema = r.u64(root, "schema_version", 0, true);
    if (r.ok && schema != 1) r.fail("unsupported configuration schema_version");
    ServerConfig loaded = config;
    const std::string mode = r.string(root, "mode", "", true);
    if (r.ok) {
        if (mode == "mock") {
            loaded.mock_mode = true;
            loaded.live_isolated = false;
            loaded.mainnet = false;
        } else if (mode == "live_isolated") {
            loaded.mock_mode = false;
            loaded.live_isolated = true;
            loaded.mainnet = false;
        } else if (mode == "mainnet") {
            loaded.mock_mode = false;
            loaded.live_isolated = false;
            loaded.mainnet = true;
        } else {
            r.fail("mode must be \"mock\", \"live_isolated\" or \"mainnet\"");
        }
    }
    loaded.bind_address = r.string(root, "bind_address", loaded.bind_address);
    const auto port = r.u64(root, "port", loaded.port);
    if (r.ok && port > 65535) r.fail("port out of range");
    else loaded.port = static_cast<std::uint16_t>(port);
    loaded.fixture_dir = r.string(root, "fixture_dir", loaded.fixture_dir);
    loaded.fixture_height = r.u64(root, "fixture_height", loaded.fixture_height);
    if (yyjson_val* epoch = r.get(root, "nonce_epoch")) {
        if (!yyjson_is_int(epoch) || yyjson_get_uint(epoch) > 0xffffffffu)
            r.fail("nonce_epoch out of range");
        else loaded.nonce_epoch = static_cast<std::uint32_t>(yyjson_get_uint(epoch));
    }
    const auto first_seq = r.u64(root, "nonce_first_sequence", loaded.nonce_first_sequence);
    if (r.ok && first_seq > 0xffffffffu) r.fail("nonce_first_sequence out of range");
    else loaded.nonce_first_sequence = static_cast<std::uint32_t>(first_seq);
    const auto max_conn = r.u64(root, "max_connections", loaded.max_connections);
    const auto max_auth = r.u64(root, "max_authenticated_sessions", loaded.max_authenticated_sessions);
    if (r.ok) {
        loaded.max_connections = static_cast<std::size_t>(max_conn);
        loaded.max_authenticated_sessions = static_cast<std::size_t>(max_auth);
    }
    loaded.mock_rpc_host = r.string(root, "mock_rpc_host", loaded.mock_rpc_host);
    const auto mock_port = r.u64(root, "mock_rpc_port", loaded.mock_rpc_port);
    if (r.ok && mock_port > 65535) r.fail("mock_rpc_port out of range");
    else loaded.mock_rpc_port = static_cast<std::uint16_t>(mock_port);
    loaded.mock_rpc_wallet_address =
        r.string(root, "mock_rpc_wallet_address", loaded.mock_rpc_wallet_address);
    loaded.daemon_rpc_host = r.string(root, "daemon_rpc_host", loaded.daemon_rpc_host);
    const auto daemon_port = r.u64(root, "daemon_rpc_port", loaded.daemon_rpc_port);
    if (r.ok && daemon_port > 65535) r.fail("daemon_rpc_port out of range");
    else loaded.daemon_rpc_port = static_cast<std::uint16_t>(daemon_port);
    loaded.daemon_wallet_address =
        r.string(root, "daemon_wallet_address", loaded.daemon_wallet_address);
    loaded.daemon_expected_nettype =
        r.string(root, "daemon_expected_nettype", loaded.daemon_expected_nettype);
    loaded.daemon_single_node = r.boolean(root, "daemon_single_node", loaded.daemon_single_node);
    loaded.allow_private_lan =
        r.boolean(root, "allow_private_lan", loaded.allow_private_lan);
    loaded.live_submit_blocks = r.boolean(root, "live_submit_blocks", loaded.live_submit_blocks);
    loaded.mock_submit_blocks = r.boolean(root, "mock_submit_blocks", loaded.mock_submit_blocks);
    loaded.mock_submission_expected_block_hash =
        r.string(root, "mock_submission_expected_block_hash",
                 loaded.mock_submission_expected_block_hash);
    loaded.volatile_mock_submission =
        r.boolean(root, "volatile_mock_submission", loaded.volatile_mock_submission);
    loaded.persistence_enabled = r.boolean(root, "persistence_enabled", loaded.persistence_enabled);
    loaded.persistence_database_path =
        r.string(root, "persistence_database_path", loaded.persistence_database_path);
    const std::string db_mode =
        r.string(root, "persistence_database_mode", "open_or_create");
    if (r.ok) {
        if (db_mode == "open_or_create")
            loaded.persistence_database_mode = PersistenceDatabaseMode::open_or_create;
        else if (db_mode == "create_new")
            loaded.persistence_database_mode = PersistenceDatabaseMode::create_new;
        else if (db_mode == "open_existing")
            loaded.persistence_database_mode = PersistenceDatabaseMode::open_existing;
        else
            r.fail("persistence_database_mode is invalid");
    }
    const std::string level = r.string(root, "log_level", "warn");
    if (r.ok) {
        if (level == "off") loaded.log_level = LogLevel::off;
        else if (level == "error") loaded.log_level = LogLevel::error;
        else if (level == "warn") loaded.log_level = LogLevel::warn;
        else if (level == "info") loaded.log_level = LogLevel::info;
        else if (level == "debug") loaded.log_level = LogLevel::debug;
        else r.fail("log_level is invalid");
    }
    loaded.telemetry_snapshot_path =
        r.string(root, "telemetry_snapshot_path", loaded.telemetry_snapshot_path);
    loaded.telemetry_snapshot_interval_ms =
        r.u64(root, "telemetry_snapshot_interval_ms", loaded.telemetry_snapshot_interval_ms);
    yyjson_doc_free(doc);
    if (!r.ok) return false;
    config = std::move(loaded);
    return true;
}

bool save_server_config_file(const std::string& path, const ServerConfig& config,
                             std::string& error) {
    error.clear();
    if (path.empty() || path.size() > 4096) {
        error = "configuration path must be bounded and nonempty";
        return false;
    }
    for (const char raw : path) {
        const auto c = static_cast<unsigned char>(raw);
        if (c < 0x20 || c == 0x7f) {
            error = "configuration path contains control characters";
            return false;
        }
    }
    std::string db_mode = "open_or_create";
    if (config.persistence_database_mode == PersistenceDatabaseMode::create_new)
        db_mode = "create_new";
    else if (config.persistence_database_mode == PersistenceDatabaseMode::open_existing)
        db_mode = "open_existing";
    std::ostringstream out;
    out << "{\n"
        << "  \"schema_version\": 1,\n"
        << "  \"mode\": "
        << quote(config.mainnet ? "mainnet"
                                : (config.live_isolated ? "live_isolated" : "mock"))
        << ",\n"
        << "  \"bind_address\": " << quote(config.bind_address) << ",\n"
        << "  \"port\": " << config.port << ",\n"
        << "  \"fixture_dir\": " << quote(config.fixture_dir) << ",\n"
        << "  \"fixture_height\": " << config.fixture_height << ",\n";
    if (config.nonce_epoch)
        out << "  \"nonce_epoch\": " << *config.nonce_epoch << ",\n";
    out << "  \"nonce_first_sequence\": " << config.nonce_first_sequence << ",\n"
        << "  \"max_connections\": " << config.max_connections << ",\n"
        << "  \"max_authenticated_sessions\": " << config.max_authenticated_sessions << ",\n"
        << "  \"mock_rpc_host\": " << quote(config.mock_rpc_host) << ",\n"
        << "  \"mock_rpc_port\": " << config.mock_rpc_port << ",\n"
        << "  \"mock_rpc_wallet_address\": " << quote(config.mock_rpc_wallet_address) << ",\n"
        << "  \"daemon_rpc_host\": " << quote(config.daemon_rpc_host) << ",\n"
        << "  \"daemon_rpc_port\": " << config.daemon_rpc_port << ",\n"
        << "  \"daemon_wallet_address\": " << quote(config.daemon_wallet_address) << ",\n"
        << "  \"daemon_expected_nettype\": " << quote(config.daemon_expected_nettype) << ",\n"
        << "  \"daemon_single_node\": " << (config.daemon_single_node ? "true" : "false") << ",\n"
        << "  \"allow_private_lan\": "
        << (config.allow_private_lan ? "true" : "false") << ",\n"
        << "  \"live_submit_blocks\": " << (config.live_submit_blocks ? "true" : "false") << ",\n"
        << "  \"mock_submit_blocks\": " << (config.mock_submit_blocks ? "true" : "false") << ",\n"
        << "  \"mock_submission_expected_block_hash\": "
        << quote(config.mock_submission_expected_block_hash) << ",\n"
        << "  \"volatile_mock_submission\": "
        << (config.volatile_mock_submission ? "true" : "false") << ",\n"
        << "  \"persistence_enabled\": " << (config.persistence_enabled ? "true" : "false") << ",\n"
        << "  \"persistence_database_path\": " << quote(config.persistence_database_path) << ",\n"
        << "  \"persistence_database_mode\": " << quote(db_mode) << ",\n"
        << "  \"log_level\": " << quote(std::string(describe(config.log_level))) << ",\n"
        << "  \"telemetry_snapshot_path\": " << quote(config.telemetry_snapshot_path) << ",\n"
        << "  \"telemetry_snapshot_interval_ms\": "
        << config.telemetry_snapshot_interval_ms << "\n"
        << "}\n";
    const std::string payload = out.str();
    const std::string temp = path + ".tmp";
    {
        std::ofstream file(temp, std::ios::binary | std::ios::trunc);
        if (!file) {
            error = "cannot write temporary configuration file: " + temp;
            return false;
        }
        file.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        if (!file) {
            error = "failed writing temporary configuration file: " + temp;
            return false;
        }
    }
#if !defined(_WIN32)
    (void)::chmod(temp.c_str(), S_IRUSR | S_IWUSR);
#endif
#if defined(_WIN32)
    if (!MoveFileExA(temp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "cannot replace configuration file: " + path;
        (void)std::remove(temp.c_str());
        return false;
    }
#else
    if (std::rename(temp.c_str(), path.c_str()) != 0) {
        error = "cannot replace configuration file: " + path;
        (void)std::remove(temp.c_str());
        return false;
    }
#endif
    return true;
}

} // namespace tst::micropool
