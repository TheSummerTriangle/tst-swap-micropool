// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 TST Swap MicroPool contributors
#pragma once

#include "tst/micropool/server_config.hpp"

#include <string>

namespace tst::micropool {

// MP-009 local JSON configuration file for the setup wizard and server
// --config. Schema v1 is strict (unknown keys rejected) and only covers
// operator configuration; it never stores credentials, private keys or chain
// data. Loading does not start a server, listener or daemon connection.
bool load_server_config_file(const std::string& path, ServerConfig& config,
                             std::string& error);

// Writes atomically via a temporary file in the same directory. On POSIX the
// created file is restricted to the owner (0600) because it can contain a
// public wallet address and local paths.
bool save_server_config_file(const std::string& path, const ServerConfig& config,
                             std::string& error);

// Shared redaction helper for setup/diagnostic rendering: never print a wallet
// address, login or secret in review output.
std::string redacted_value(bool present);

} // namespace tst::micropool
