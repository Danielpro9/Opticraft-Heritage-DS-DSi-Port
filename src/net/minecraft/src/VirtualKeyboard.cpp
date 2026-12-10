#include "VirtualKeyboard.h"
#include "java/String.h"

#if defined(PS2_PLATFORM) || defined(WII_PLATFORM) || defined(DSI_PLATFORM)

#include "platform/ConsoleInputClock.h"
#include "GuiTextField.h"
#include "FontRenderer.h"
#include "lwjgl/Keyboard.h"
#include "platform/Input.h"
#ifdef DSI_PLATFORM
#include "Minecraft.h"
#include "dsi/minecraft/DsiBottomCanvas.h"
#endif


#ifdef DSI_PLATFORM
namespace
{
	// Bottom-screen layout, in the canvas' own 256x192 pixels. The 4x11 letter
	// grid is the same one the buttons navigate; a row of larger touch keys
	// sits under it.
	constexpr int DSI_GRID_X = 7, DSI_GRID_Y = 28, DSI_KEY_W = 22, DSI_KEY_H = 22;
	constexpr int DSI_SPECIAL_Y = 120, DSI_SPECIAL_H = 22;
	enum { DSI_HIT_SHIFT = 100, DSI_HIT_SPACE, DSI_HIT_DELETE, DSI_HIT_CLEAR, DSI_HIT_ENTER, DSI_HIT_OK };
	struct DsiSpecialKey { const char* label; int x; int w; int code; };
	const DsiSpecialKey DSI_SPECIAL[] = {
		{ "Aa",    14, 30, DSI_HIT_SHIFT  },
		{ "Space", 46, 68, DSI_HIT_SPACE  },
		{ "Del",  116, 30, DSI_HIT_DELETE },
		{ "Clr",  148, 30, DSI_HIT_CLEAR  },
		{ "Send", 180, 30, DSI_HIT_ENTER  },
		{ "OK",   212, 30, DSI_HIT_OK     },
	};
}
#endif

namespace
{
	// 4 rows x 11 columns. Shift uppercases the letters; digits/symbols are
	// unchanged. Covers world names, seeds and chat. Space/backspace/etc. are on
	// the face buttons (see render() help line).
	const char* KB_ROWS[] = {
		"1234567890?",
		"qwertyuiop!",
		"asdfghjkl_=",
		"zxcvbnm/.-:",
	};
	// The digit row with Shift ("Aa"): the usual symbols over the digits, so
	// '@' (moved off the letter row to make room for '!') is Shift+2.
	const char* KB_SHIFT_DIGITS = "!@#$%&*()+;";
	const int KB_COLS_ALL = 11;

	char kbKey(int row, int col, bool shifted)
	{
		const char c = KB_ROWS[row][col];
		if (!shifted)
			return c;
		if (c >= 'a' && c <= 'z')
			return (char)(c - 'a' + 'A');
		if (row == 0 && col < KB_COLS_ALL)
			return KB_SHIFT_DIGITS[col];
		return c;
	}
	const int KB_COLS     = 11;
	const int KB_ROWCOUNT = 4;

	// Shared with the container slot navigation, which needs the same clock for
	// the same reason: see ConsoleInputClock.h.
	int nowMs()
	{
		return consoleInputNowMs();
	}
}

VirtualKeyboard& VirtualKeyboard::instance()
{
	static VirtualKeyboard s_kb;
	return s_kb;
}

void VirtualKeyboard::resetSelection()
{
	selX = 0;
	selY = 0;
	shift = false;
}

void VirtualKeyboard::notifyFocus(GuiTextField* field, bool focused)
{
	if (focused)
	{
		if (focusedField != field)
		{
			focusedField = field;
			resetSelection();
		}
		lastHeld = platformTextInputSnapshot().held;
		nextRepeatMs = nowMs() + 250;
	}
	else if (focusedField == field)
	{
		focusedField = nullptr;
		platformNotifyTextInputClosed();
	}
	platformSetTextInputExclusive(focusedField != nullptr);
}

void VirtualKeyboard::tick()
{
	if (!isActive())
		return;

	unsigned int held = 0;
	unsigned int pressed = 0;
	const PlatformTextInputSnapshot pad = platformTextInputSnapshot();
	if (!pad.connected)
		return;
	held = pad.held;
	pressed = pad.pressed;
	lastHeld = held;

#ifdef DSI_PLATFORM
	// Touch panel = the keys of the bottom-screen keyboard. A key types when
	// the stylus lifts off it (the key under it then, from a steady sample:
	// typing on the first sample of a touch missed or hit the wrong key, and a
	// tap between two game ticks was lost). The key under the stylus is lit
	// while it is down; Del and Space repeat while held.
	{
		const auto hitAt = [](int tx, int ty) -> int
		{
			if (tx >= DSI_GRID_X && ty >= DSI_GRID_Y &&
				tx < DSI_GRID_X + KB_COLS * DSI_KEY_W && ty < DSI_GRID_Y + KB_ROWCOUNT * DSI_KEY_H)
				return ((ty - DSI_GRID_Y) / DSI_KEY_H) * KB_COLS + (tx - DSI_GRID_X) / DSI_KEY_W;
			if (ty >= DSI_SPECIAL_Y && ty < DSI_SPECIAL_Y + DSI_SPECIAL_H)
				for (const DsiSpecialKey& key : DSI_SPECIAL)
					if (tx >= key.x && tx < key.x + key.w)
						return key.code;
			return -1;
		};
		const int nowTouchMs = nowMs();
		if (pad.pointerPressed)
		{
			touchRepeated = false;
			touchNextRepeatMs = nowTouchMs + 400;
		}
		const bool held = pad.pointerValid && pad.pointerWidth == 256 && pad.pointerHeight == 192;
		if (held)
		{
			const int hit = hitAt(pad.pointerX, pad.pointerY);
			if (hit != touchHit)
				touchNextRepeatMs = nowTouchMs + 400;
			touchHit = hit;
			if ((hit == DSI_HIT_DELETE || hit == DSI_HIT_SPACE) && nowTouchMs >= touchNextRepeatMs)
			{
				touchNextRepeatMs = nowTouchMs + 80;
				touchRepeated = true;
				touchKey(hit);
			}
		}
		if (pad.pointerReleased)
		{
			const int hit = hitAt(pad.releaseX, pad.releaseY);
			if (!touchRepeated)
				touchKey(hit);
			if (hit >= 0 && hit < KB_COLS * KB_ROWCOUNT)
			{
				selX = hit % KB_COLS;
				selY = hit / KB_COLS;
			}
			touchRepeated = false;
		}
		if (!held)
			touchHit = -1;
		if (!isActive())
			return;
	}
#else
	// Pointer coordinates use the physical framebuffer while this overlay uses
	// Minecraft's scaled GUI canvas. Convert them before hit-testing the keys.
	if (pad.pointerValid && pad.pointerWidth > 0 && pad.pointerHeight > 0 &&
		lastScreenWidth > 0 && lastScreenHeight > 0)
	{
		const int pointerX = pad.pointerX * lastScreenWidth / pad.pointerWidth;
		const int pointerY = pad.pointerY * lastScreenHeight / pad.pointerHeight;
		const int keyW = 22, keyH = 18, gap = 3;
		const int panelW = KB_COLS * keyW + gap * 2;
		const int panelH = KB_ROWCOUNT * keyH + 50;
		const int px = (lastScreenWidth - panelW) / 2;
		const int py = lastScreenHeight - panelH - 4;
		const int gridY = py + 16;
		const int col = (pointerX - px - gap) / keyW;
		const int row = (pointerY - gridY) / keyH;
		if (pointerX >= px + gap && pointerY >= gridY &&
			col >= 0 && col < KB_COLS && row >= 0 && row < KB_ROWCOUNT &&
			pointerX < px + gap + KB_COLS * keyW &&
			pointerY < gridY + KB_ROWCOUNT * keyH)
		{
			selX = col;
			selY = row;
		}
	}
#endif

	int moveX = 0, moveY = 0;
	const unsigned int keyLeft = PLATFORM_TEXT_LEFT, keyRight = PLATFORM_TEXT_RIGHT;
	const unsigned int keyUp = PLATFORM_TEXT_UP, keyDown = PLATFORM_TEXT_DOWN;
	const unsigned int keyType = PLATFORM_TEXT_TYPE, keyBack = PLATFORM_TEXT_BACK;
	const unsigned int keySpace = PLATFORM_TEXT_SPACE, keyShift = PLATFORM_TEXT_SHIFT;
	const unsigned int keyEnter = PLATFORM_TEXT_ENTER, keyClose = PLATFORM_TEXT_CLOSE;
	const unsigned int keyClear = PLATFORM_TEXT_CLEAR;
	if (pressed & keyLeft)  moveX = -1;
	if (pressed & keyRight) moveX = 1;
	if (pressed & keyUp)    moveY = -1;
	if (pressed & keyDown)  moveY = 1;

	// D-pad auto-repeat for held directions.
	const int now = nowMs();
	const unsigned int heldDpad = held & (keyLeft | keyRight | keyUp | keyDown);
	if (!moveX && !moveY && heldDpad && now >= nextRepeatMs)
	{
		if (held & keyLeft)  moveX = -1;
		if (held & keyRight) moveX = 1;
		if (held & keyUp)    moveY = -1;
		if (held & keyDown)  moveY = 1;
		nextRepeatMs = now + 90;
	}
	else if (pressed & heldDpad)
	{
		nextRepeatMs = now + 250;
	}

	selX += moveX;
	selY += moveY;
	if (selX < 0) selX = KB_COLS - 1;
	if (selX >= KB_COLS) selX = 0;
	if (selY < 0) selY = KB_ROWCOUNT - 1;
	if (selY >= KB_ROWCOUNT) selY = 0;

	// Cross: type the selected key.
	if (pressed & keyType)
	{
		const char c = kbKey(selY, selX, shift);
		lwjgl::Keyboard::detail::pushChar((int)(unsigned char)c);
	}
	// Square: backspace.
	if (pressed & keyBack)
	{
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_BACK, true);
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_BACK, false);
	}
	// Select: space.
	if (pressed & keySpace)
		lwjgl::Keyboard::detail::pushChar((int)' ');
	// Triangle: toggle shift (caps).
	if (pressed & keyShift)
		shift = !shift;
	// Start: Enter (submits chat / confirms the field).
	if (pressed & keyEnter)
	{
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_RETURN, true);
		lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_RETURN, false);
	}
	// Circle: close the keyboard by unfocusing the field (back to cursor nav).
	if (pressed & keyClose)
	{
		if (focusedField)
			focusedField->setFocused(false); // -> notifyFocus(this, false)
	}
	// R (DSi only -- see mapTextButtons()): erase the whole field in one
	// press, added on request as a faster alternative to repeatedly
	// backspacing a long value (a server IP, for instance) one character at
	// a time. setText() already resets the cursor to the (now zero) end of
	// the field itself, same as typing normally would.
	if (pressed & keyClear)
	{
		if (focusedField)
			focusedField->setText("");
	}
}

#ifdef DSI_PLATFORM
void VirtualKeyboard::touchKey(int hit)
{
	if (hit < 0 || focusedField == nullptr)
		return;
	if (hit < KB_COLS * KB_ROWCOUNT)
	{
		const char c = kbKey(hit / KB_COLS, hit % KB_COLS, shift);
		lwjgl::Keyboard::detail::pushChar((int)(unsigned char)c);
		return;
	}
	switch (hit)
	{
		case DSI_HIT_SHIFT:
			shift = !shift;
			break;
		case DSI_HIT_SPACE:
			lwjgl::Keyboard::detail::pushChar((int)' ');
			break;
		case DSI_HIT_DELETE:
			lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_BACK, true);
			lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_BACK, false);
			break;
		case DSI_HIT_CLEAR:
			focusedField->setText("");
			break;
		case DSI_HIT_ENTER:
			lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_RETURN, true);
			lwjgl::Keyboard::detail::pushKey(lwjgl::Keyboard::KEY_RETURN, false);
			break;
		case DSI_HIT_OK:
			focusedField->setFocused(false);
			break;
		default:
			break;
	}
}

bool VirtualKeyboard::renderBottom(FontRenderer* font, Minecraft* mc)
{
	if (mc == nullptr || !dsiBottomCanvasBegin(mc, 256, 192))
		return false;

	drawRect(0, 0, 256, 192, 0xff202020);

	// What is being typed, scrolled so the end stays in view.
	jstring preview = focusedField->getText() + "_";
	const int previewW = 236;
	bool clipped = false;
	while (String::utf16Length(preview) > 1 && font->getStringWidth(preview) > previewW)
	{
		preview = String::substringUtf16(preview, 1, String::utf16Length(preview));
		clipped = true;
	}
	if (clipped)
		preview = "<" + String::substringUtf16(preview, 1, String::utf16Length(preview));
	drawRect(4, 4, 252, 24, 0xff707070);
	drawRect(5, 5, 251, 23, 0xff000000);
	drawString(font, preview, 9, 10, shift ? 0xffff80 : 0xffffff);

	for (int row = 0; row < KB_ROWCOUNT; row++)
	{
		for (int col = 0; col < KB_COLS; col++)
		{
			const int x0 = DSI_GRID_X + col * DSI_KEY_W;
			const int y0 = DSI_GRID_Y + row * DSI_KEY_H;
			// The key under the stylus, else the D-pad's cursor.
			const bool sel = touchHit >= 0 ? touchHit == row * KB_COLS + col : (selX == col && selY == row);
			drawRect(x0, y0, x0 + DSI_KEY_W - 2, y0 + DSI_KEY_H - 2, sel ? 0xffffffff : 0xff707070);
			drawRect(x0 + 1, y0 + 1, x0 + DSI_KEY_W - 3, y0 + DSI_KEY_H - 3, sel ? 0xff606060 : 0xff101010);
			const char ch = kbKey(row, col, shift);
			const char s[2] = { ch, 0 };
			drawString(font, std::string(s), x0 + (DSI_KEY_W - 2 - font->getStringWidth(s)) / 2, y0 + 7, 0xffffff);
		}
	}

	for (const DsiSpecialKey& key : DSI_SPECIAL)
	{
		const bool sel = (touchHit == key.code) || (key.code == DSI_HIT_SHIFT && shift);
		drawRect(key.x, DSI_SPECIAL_Y, key.x + key.w, DSI_SPECIAL_Y + DSI_SPECIAL_H, sel ? 0xffffffff : 0xff707070);
		drawRect(key.x + 1, DSI_SPECIAL_Y + 1, key.x + key.w - 1, DSI_SPECIAL_Y + DSI_SPECIAL_H - 1, sel ? 0xff606060 : 0xff101010);
		drawString(font, key.label, key.x + (key.w - font->getStringWidth(key.label)) / 2, DSI_SPECIAL_Y + 7,
			key.code == DSI_HIT_OK ? 0x80ff80 : 0xffffff);
	}

	drawString(font, "Tap a key, or D-pad + A", 14, 152, 0xaaaaaa);
	drawString(font, "Send = send/confirm (or START), OK = close", 14, 164, 0xaaaaaa);
	dsiBottomCanvasEnd();
	return true;
}
#endif

void VirtualKeyboard::render(FontRenderer* font, int_t screenWidth, int_t screenHeight, Minecraft* mc)
{
	if (!isActive() || font == nullptr)
		return;
#ifdef DSI_PLATFORM
	// On the touch screen, where the keys can be tapped.
	if (renderBottom(font, mc))
		return;
#endif

	lastScreenWidth = screenWidth;
	lastScreenHeight = screenHeight;
	const int keyW = 22, keyH = 18, gap = 3;
	const int panelW = KB_COLS * keyW + gap * 2;
	const PlatformKeyboardHints& hints = platformKeyboardHints();
	const int hintHeight = hints.lineCount > 1 ? hints.lineCount * 10 + 20 : 30;
	const int panelH = KB_ROWCOUNT * keyH + hintHeight;
	const int px = (screenWidth - panelW) / 2;
	const int py = screenHeight - panelH - 4;

	drawRect(px - 2, py - 2, px + panelW + 2, py + panelH + 2, 0xdd000000);
	drawRect(px, py, px + panelW, py + panelH, 0xff202020);

	// Keep the active text visible even when the keyboard covers the original
	// field. Long values scroll from the left so the insertion end stays shown.
	jstring preview = focusedField->getText() + "_";
	const int previewW = panelW - 10;
	bool clipped = false;
	while (String::utf16Length(preview) > 1 && font->getStringWidth(preview) > previewW)
	{
		preview = String::substringUtf16(preview, 1, String::utf16Length(preview));
		clipped = true;
	}
	if (clipped)
	{
		preview = "<" + preview;
		while (String::utf16Length(preview) > 1 && font->getStringWidth(preview) > previewW)
		{
			const int_t length = String::utf16Length(preview);
			preview = String::substringUtf16(preview, 0, 1) + String::substringUtf16(preview, 2, length);
		}
	}
	drawRect(px + 3, py + 3, px + panelW - 3, py + 14, 0xff000000);
	drawString(font, preview, px + 5, py + 5, shift ? 0xffff80 : 0xffffff);

	const int gridY = py + 16;
	for (int row = 0; row < KB_ROWCOUNT; row++)
	{
		for (int col = 0; col < KB_COLS; col++)
		{
			const int x0 = px + gap + col * keyW;
			const int y0 = gridY + row * keyH;
			const bool sel = (row == selY && col == selX);
			drawRect(x0, y0, x0 + keyW - 2, y0 + keyH - 2, sel ? 0xffffffff : 0xff707070);
			drawRect(x0 + 1, y0 + 1, x0 + keyW - 3, y0 + keyH - 3, sel ? 0xff606060 : 0xff101010);
			const char ch = kbKey(row, col, shift);
			const char s[2] = { ch, 0 };
			drawString(font, std::string(s), x0 + 8, y0 + 5, 0xffffff);
		}
	}

	for (int line = 0; line < hints.lineCount; ++line)
	{
		if (hints.lines[line] != nullptr)
			drawString(font, hints.lines[line], px + 2, py + panelH - (hints.lineCount - line) * 10, 0xcccccc);
	}
}

#endif // PS2_PLATFORM || WII_PLATFORM
