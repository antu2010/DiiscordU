// Screen geometry in the virtual 1280x720 space. The TV and the GamePad (854x480, same 16:9) both draw in it; the
// renderer scales. Touch arrives in the same space (platform/input.cpp), so drawing and hit-testing share these numbers.
#pragma once

namespace ui {
namespace layout {

static const float W = 1280.0f, H = 720.0f;

// ---- GamePad: a desktop-style Discord. Left to right: server rail, channel sidebar, chat. -------------------------------------
static const float RAIL_W = 84.0f;
static const float SIDE_X0 = 84.0f, SIDE_X1 = 364.0f;
static const float TOP_H = 58.0f;                                    // the sidebar's server name and the chat's channel header
static const float USER_Y0 = 650.0f, USER_Y1 = 720.0f;               // your own panel (avatar, name, mic / headphones / settings)
static const float VOICE_Y0 = 528.0f, VOICE_Y1 = 644.0f;             // "Voice Connected" panel, while in a call
static const float SIDE_LIST_Y0 = 62.0f;
static const float CHAT_X0 = 364.0f;
static const float D_MSG_X0 = 388.0f, D_MSG_X1 = 1262.0f;            // the messages
static const float D_MSG_Y0 = 66.0f, D_MSG_Y1 = 602.0f;
static const float QUICK_Y0 = 610.0f, QUICK_Y1 = 642.0f;             // the quick-reply chips
static const float D_COMP_Y0 = 650.0f, D_COMP_Y1 = 708.0f;           // the composer
static const float AVATAR_R = 22.0f;
static const float RAIL_ITEM = 70.0f, RAIL_R = 28.0f, RAIL_Y0 = 12.0f;
static const float ROW_H = 44.0f, CAT_H = 40.0f, VMEM_H = 38.0f;     // sidebar rows: a channel, a category name, a person in a voice channel

// ---- TV ---------------------------------------------------------------------------------------------------------------
static const float HEADER_H = 96.0f;
static const float T_MSG_X0 = 48.0f, T_MSG_X1 = 1232.0f;
static const float T_MSG_Y0 = 112.0f, T_MSG_Y1 = 650.0f;
static const float FOOTER_Y = 680.0f;

// Login
static const float LOGIN_X = 600.0f, LOGIN_W = 620.0f, LOGIN_TOP = 190.0f, LOGIN_ROW_H = 76.0f, LOGIN_ROW_GAP = 16.0f;

} // namespace layout
} // namespace ui
