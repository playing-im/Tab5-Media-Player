/* SPDX-License-Identifier: MIT */
#include "portal_palette.hpp"

PortalPalette portal_palette_for(bool benben, bool dark) {
    PortalPalette p;
    if (dark) {
        if (benben) {
            p.solid = 0x3B3C45;
            p.rule = 0x54585D;
            p.accent = 0x38BDF8;
            p.empty_opa = static_cast<lv_opa_t>(255 * 15 / 100);
        } else {
            p.solid = 0x3B3535;
            p.rule = 0x756262;
            p.accent = 0xFBBF24;
            p.empty_opa = static_cast<lv_opa_t>(255 * 45 / 100);
        }
        return p;
    }
    p.bg = 0xD6D3D1;
    p.solid = 0xFFFFFF;
    p.rule = 0xA8A29E;
    p.text = 0x1C1917;
    p.muted = 0x57534E;
    p.underline = 0xF59E0B;
    p.today_bg = 0xA8A29E;
    p.empty_opa = static_cast<lv_opa_t>(255 * 45 / 100);
    p.accent = benben ? 0x0369A1 : 0xB45309;
    return p;
}

uint32_t portal_status_color(const std::string &status) {
    if (status == "planning") return 0x3B82F6;
    if (status == "active") return 0xF59E0B;
    if (status == "testing") return 0xA855F7;
    if (status == "paused") return 0x94A3B8;
    if (status == "completed") return 0x10B981;
    if (status == "archived") return 0x64748B;
    return 0x94A3B8;
}
