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

#pragma once

#include "interface.h"
#include "packages/pkg.h"
#include "util/fs.h"
#include "app/state.h"
#include "emuenv/state.h"
#include "packages/sfo.h"

#include <cstdint>
#include <string>
#include <vector>

extern "C" {

struct PackageHeader {
    uint32_t magic;
    uint16_t revision;
    uint16_t type;
    uint32_t info_offset;
    uint32_t info_count;
    uint32_t header_size;
    uint32_t file_count;
    uint64_t total_size;
    uint64_t data_offset;
    uint64_t data_size;
    char content_id[0x30];
    uint8_t digest[0x10];
    uint8_t pkg_data_iv[0x10];
    uint8_t pkg_signatures[0x40];
};

struct SfoApplicationInfo {
    std::string app_version;
    std::string app_category;
    std::string app_content_id;
    std::string app_addcont;
    std::string app_savedata;
    std::string app_parental_level;
    std::string app_short_title;
    std::string app_title;
    std::string app_title_id;

    SfoApplicationInfo(const sfo::SfoAppInfo &o) {
        app_version = o.app_version;
        app_category = o.app_category;
        app_content_id = o.app_content_id;
        app_addcont = o.app_addcont;
        app_savedata = o.app_savedata;
        app_parental_level = o.app_parental_level;
        app_short_title = o.app_short_title;
        app_title = o.app_title;
        app_title_id = o.app_title_id;
    }
};

struct ApplicationEntry {
    std::string app_ver;
    std::string category;
    std::string content_id;
    std::string addcont;
    std::string savedata;
    std::string parental_level;
    std::string stitle;
    std::string title;
    std::string title_id;
    std::string path;
    std::string icon_path;

    ApplicationEntry(const app::AppEntry &o) {
        app_ver = o.app_ver;
        category = o.category;
        content_id = o.content_id;
        addcont = o.addcont;
        savedata = o.savedata;
        parental_level = o.parental_level;
        stitle = o.stitle;
        title = o.title;
        title_id = o.title_id;
        path = o.path;
        icon_path = o.icon_path;
    }
};

// Archive and application management.
bool unzip_file(const char *zip_path, const char *destination);
void print_about();
void init_paths(Root &root_paths);
void initialize_folders(std::string document_directory);
void initialize_compatibility(std::string document_directory);

bool install_license(std::string path_or_zrif);
using FirmwareProgressCallback = void (*)(uint32_t /* progress */, void * /* context */);
std::string install_firmware(std::string path, FirmwareProgressCallback callback, void *context);
bool firmware_installed(void);
std::string firmware_version(void);

PackageHeader get_package_header(std::string path, void *context);
std::string get_package_title();
using PackageProgressCallback = void (*)(float, bool, void *);
using PackageZrifCallback = void (*)(std::string, std::string, bool, void *);
void zrif_exists(std::string path, PackageHeader pkg_header, PackageZrifCallback callback, void *context);
void install_package_with_zrif(std::string path, std::string zrif, PackageProgressCallback callback, void *context);
void install_archive(std::string path, PackageProgressCallback callback, void *context);

std::vector<ApplicationEntry> scan_and_get_apps();
void delete_app(std::string path);
int64_t app_size(std::string path, std::string title_id);

// Emulator session lifecycle. The native view is passed to the iOS frame host.
void boot_game(std::string title_id, std::string fonts_directory, void *context, uint32_t width, uint32_t height);
void stop_game();

// Input forwarding from the iOS frontend.
void update_touch_position(float x, float y, bool pressed_left, bool pressed_right);
void button_press(int button);
void button_release(int button);
void drag_stick(int axis_x, int axis_y, int16_t x, int16_t y);
void release_stick(int axis_x, int axis_y);
}
