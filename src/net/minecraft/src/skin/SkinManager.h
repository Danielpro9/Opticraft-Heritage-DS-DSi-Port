#pragma once

#include <string>
#include <vector>

// Ported from upstream OptiCraft Heritage Edition (src/net/minecraft/src/skin/)
// with one deliberate scope cut for this fork: no in-game "install from SD
// browser" flow (GuiLoadSkinsMenu/GuiLoadSkinsList/GuiConfirmSkinInstall
// upstream ship alongside this). The player manages the skins folder from a
// computer, same as every other file this project already expects on the SD
// card -- scanCustomSkins() below just picks up whatever is there. See
// GuiSkinSelector.h for the DSi-side selection screen this backs.
struct SkinEntry
{
    std::string id;          // Internal ID, e.g. "Steve", "custom_Goku"
    std::string name;        // Display name, e.g. "Steve", "Goku"
    std::string skinPath;    // 64x64 or full skin path
    std::string modelPath;   // 64x32 model texture path
    std::string frontPath;   // 16x32 2D front preview path (or empty if custom/none)
    bool isCustom = false;
    std::string filePath;    // Source file path on disk
};

class SkinManager
{
public:
    static void init();
    static void scanCustomSkins();

    // Pack / Tab support
    static int getPackCount();
    static std::string getPackName(int packIndex);
    static const std::vector<SkinEntry>& getSkinsForPack(int packIndex);
    static int getSkinCountForPack(int packIndex);
    static const SkinEntry* getSkin(int packIndex, int skinIndex);

    static int getSelectedPackIndex();
    static void setSelectedPackIndex(int packIndex);

    // Custom skin management
    static std::string getSkinsDir();
    static bool deleteCustomSkin(const std::string &id);
    static const std::vector<SkinEntry>& getCustomSkins();

    // Backward-compatible methods operating on current pack
    static const std::vector<SkinEntry>& getSkins();
    static int getSkinCount();
    static const SkinEntry* getSkin(int index);
    static const SkinEntry* getSkinById(const std::string& id);
    static int getIndexById(const std::string& id);

    static std::string getSelectedSkinId();
    static void setSelectedSkinId(const std::string& id);
    static int getSelectedIndex();
    static void setSelectedIndex(int index);

    // Returns the texture path for the player model (e.g. "/mob/char.png" or
    // a custom scanned path)
    static std::string getActiveSkinTexture();
    static std::string getDefaultSkinTexture();

    // ---- Open to LAN: a custom skin is sent to the other consoles once, in a
    // packed form (64x32, 16 bits a pixel: 15-bit colour + 1-bit alpha).
    static constexpr std::size_t kNetworkSkinBytes = 64 * 32 * 2;
    // Packs the selected skin's model texture into out (kNetworkSkinBytes). False
    // for the built-in skin, or a file that is not a 64x32 PNG: nothing to send.
    static bool packActiveSkinForNetwork(std::vector<unsigned char> &out);
    // Writes a received skin to the cache folder as a PNG (once per distinct skin)
    // and returns the texture path the renderer loads it from; empty on failure.
    static std::string installNetworkSkin(const unsigned char *packed, std::size_t size, unsigned hash);
};
