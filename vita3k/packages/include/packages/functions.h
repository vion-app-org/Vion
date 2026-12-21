// Vita3K emulator project
// Copyright (C) 2026 Vita3K team
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

/**
 * @file functions.h
 * @brief Software package (`.pkg`) and license handling functions
 */

#pragma once

#include <functional>
#include <string>
#include <util/fs.h>

std::string install_pup(const fs::path &vita_fs_path, const fs::path &pup_path, const std::function<void(uint32_t)> &progress_callback = nullptr);

/**
 * @brief Get the version of the firmware installed in `vita_fs_path`, e.g. "3.740".
 * @return The version string, or an empty string if no firmware is installed or the
 *         firmware was installed before Vita3K started saving the version.
 */
std::string get_installed_firmware_version(const fs::path &vita_fs_path);
